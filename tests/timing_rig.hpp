// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <format>
#include <functional>
#include <glaze/glaze.hpp>
#include <map>
#include <memory>
#include <morph/core/backend.hpp>
#include <morph/table/data_source.hpp>
#include <morph/table/description.hpp>
#include <morph/table/query.hpp>
#include <morph/table/state_store.hpp>
#include <morph/ui/interpreter.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui_table_model_support.hpp"
#include "ui_table_support.hpp"

/// @file
/// @brief The timing rig: it holds what a command, an edit or a save waits for, changes something else on the screen,
///        and answers then.
///
/// `play` runs an operation twice against a server that keeps what is saved: once answered before the change, once
/// answered after it. The order of the two is the only difference, so both runs must end alike: the same writes, made
/// by the same person to the same record, the same requests to the host, and the same screen.
/// `docs/spec/testing_strategy.md`, "Timing rig", says how an operation is added.

namespace morph::ui::testing {

/// @brief What happens while an answer is held.
enum class Meanwhile : std::uint8_t {
    OtherRecord,   ///< The key moves: the person picks another record.
    ThereAndBack,  ///< The key moves to another record and back.
    OtherPerson,   ///< Another person signs in, and the old screens close only after the answers came.
    RowsMoved,     ///< Someone else's rows arrive in front of the row, and the order turns round.
    RowGone,       ///< The row leaves the list.
    PageClosed,    ///< The screen closes, and is opened anew once everything is answered.
    PageReopened,  ///< The screen closes and is opened again at once.
    Reconnected,   ///< The connection was replaced: what was held on the old one is answered by its loss.
};

/// @brief Every change, for a loop.
inline constexpr std::array kMeanwhile{Meanwhile::OtherRecord,  Meanwhile::ThereAndBack, Meanwhile::OtherPerson,
                                       Meanwhile::RowsMoved,    Meanwhile::RowGone,      Meanwhile::PageClosed,
                                       Meanwhile::PageReopened, Meanwhile::Reconnected};

/// @brief A change's name, for a failure's text.
/// @param change The change.
/// @return Its name.
inline std::string_view nameOf(Meanwhile change) {
    switch (change) {
        case Meanwhile::OtherRecord:
            return "another record";
        case Meanwhile::ThereAndBack:
            return "another record and back";
        case Meanwhile::OtherPerson:
            return "another person";
        case Meanwhile::RowsMoved:
            return "rows moved";
        case Meanwhile::RowGone:
            return "row gone";
        case Meanwhile::PageClosed:
            return "page closed";
        case Meanwhile::PageReopened:
            return "page reopened";
        case Meanwhile::Reconnected:
            return "reconnected";
        default:  // for -Wswitch-default only: every change is listed
            return "";
    }
}

/// @brief How the held calls end.
enum class Answer : std::uint8_t {
    Done,     ///< The server did what was asked.
    Refused,  ///< The server refused, and did nothing.
    Lost,     ///< The server did it, and the connection went before its reply.
};

/// @brief An answer's name, for a failure's text.
/// @param answer The answer.
/// @return Its name.
inline std::string_view nameOf(Answer answer) {
    switch (answer) {
        case Answer::Done:
            return "done";
        case Answer::Refused:
            return "refused";
        case Answer::Lost:
            return "lost";
        default:  // for -Wswitch-default only: every answer is listed
            return "";
    }
}

/// @brief In which order several held calls are answered.
enum class Release : std::uint8_t {
    OldestFirst,  ///< As they were made.
    NewestFirst,  ///< The other way round.
};

/// @brief A screen with an operation in flight, and the server, the host and the person around it.
///
/// Records 1 to 3 are instances of `Lims_SampleModel`; the state `id` names the one shown. The server does what a
/// call asks when the call arrives, so a held reply tells what was true then.
class TimingRig {
public:
    /// @brief A rig whose held calls end as @p answer says.
    /// @param answer How they end.
    explicit TimingRig(Answer answer) : _answer{answer} {
        for (std::int64_t id = 1; id <= 3; ++id) {
            _records.emplace(id, Record{.name = std::format("name{}", id), .note = std::format("note{}", id)});
            for (std::int64_t item = 1; item <= 3; ++item) {
                std::int64_t const key = (id * 10) + item;
                _items[id].emplace(key, std::format("item{}", key));
                _cells[id].emplace(item, table_model_support::editRow(item, (id * 100) + item));
            }
        }
        _rows = {1, 2, 3};
        declareActions();
        _host.rig = this;
        _h.session.setSessionValues({{"principal", Value{_person}}});
    }

    TimingRig(TimingRig const&) = delete;
    TimingRig& operator=(TimingRig const&) = delete;
    TimingRig(TimingRig&&) = delete;
    TimingRig& operator=(TimingRig&&) = delete;
    ~TimingRig() = default;

    /// @brief Opens the operation's screen, everything answered.
    /// @param document The document.
    void open(std::string document) {
        _document = std::move(document);
        mount();
    }

    /// @brief Runs a gesture; what it asks for is held.
    /// @param gesture The gesture.
    void hold(std::function<void()> const& gesture) {
        _holding = true;
        gesture();
        settle();
        _holding = false;
    }

    /// @brief How many answers are held.
    /// @return The count.
    [[nodiscard]] std::size_t held() const { return _held.size(); }

    /// @brief Answers everything held.
    /// @param order Which first.
    void release(Release order) {
        while (!_held.empty()) {
            auto const next = order == Release::OldestFirst ? _held.begin() : std::prev(_held.end());
            auto const answer = std::move(*next);
            _held.erase(next);
            answer();
            settle();
        }
    }

    /// @brief Makes a change.
    /// @param change The change.
    void make(Meanwhile change) {
        switch (change) {
            case Meanwhile::OtherRecord:
                click("go-2");
                break;
            case Meanwhile::ThereAndBack:
                click("go-2");
                click("go-1");
                break;
            case Meanwhile::OtherPerson:
                _person = "bob";
                _h.session.clear();
                _h.session.setSessionValues({{"principal", Value{_person}}});
                break;
            case Meanwhile::RowsMoved:
                _records.emplace(9, Record{.name = "name9", .note = "note9"});
                _rows = {9, 3, 2, 1};
                tell("Rig_Row");
                break;
            case Meanwhile::RowGone:
                std::erase(_rows, 1);
                tell("Rig_Row");
                break;
            case Meanwhile::PageClosed:
                _screen.reset();
                break;
            case Meanwhile::PageReopened:
                _screen.reset();
                settle();
                mount();
                break;
            case Meanwhile::Reconnected:
                _h.session.reconnected();
                break;
            default:  // for -Wswitch-default only: every change is listed
                break;
        }
        settle();
    }

    /// @brief Lets every timer run out, and opens the screen a closed or a replaced one makes way for.
    /// @param change The change that was made.
    void finish(Meanwhile change) {
        settle();
        if (change == Meanwhile::OtherPerson || _left) {
            _screen.reset();
            settle();
        }
        for (int step = 0; step < 6; ++step) {
            _h.advance(std::chrono::seconds{1});
            settle();
        }
        if (_screen == nullptr) {
            mount();
        }
    }

    /// @brief Clicks a button, then answers what is not held.
    /// @param testId The button's test id.
    void click(std::string_view testId) {
        _h.backend.click(_h.byTestId("Button", testId));
        settle();
    }

    /// @brief Asks the screen to close, as its host does.
    void requestClose() {
        static_cast<void>(_screen->beginClose());
        settle();
    }

    /// @brief Types into a text input and commits it, as a person who then leaves the field does.
    /// @param testId The input's test id.
    /// @param text   The text.
    void type(std::string_view testId, std::string text) {
        int const input = _h.byTestId("TextInput", testId);
        _h.backend.edit(input, std::move(text));
        settle();
        _h.backend.commit(input);
        settle();
    }

    /// @brief Types into a cell of the table `t` and leaves it.
    /// @param viewRow The row, from 0.
    /// @param column  The column.
    /// @param text    The text.
    void typeCell(std::size_t viewRow, std::string_view column, std::string const& text) {
        int const table = _h.byTestId("Table", "t");
        _h.backend.clickCell(table, viewRow, columnIndex(_h, column));
        settle();
        _h.backend.typeInto(table, text);
        settle();
        _h.backend.press(table, "Tab");
        settle();
    }

    /// @brief The backend, for a gesture of its own.
    /// @return It.
    [[nodiscard]] RecordingBackend& backend() noexcept { return _h.backend; }

    /// @brief A widget by its kind and test id.
    /// @param kind   The kind.
    /// @param testId The test id.
    /// @return Its id.
    [[nodiscard]] int widget(std::string_view kind, std::string_view testId) const {
        return _h.byTestId(kind, testId);
    }

    /// @brief Answers what is not held and runs what is posted, until nothing is left.
    void settle() {
        for (int round = 0; round < 200; ++round) {
            _h.settle();
            if (_seen == _h.dispatcher.calls.size()) {
                return;
            }
            for (; _seen < _h.dispatcher.calls.size(); ++_seen) {
                serve(_seen);
            }
        }
        FAIL("the screen goes on asking");
    }

    /// @brief The writes the server ran, each `person instance action body`, oldest first.
    /// @return They.
    [[nodiscard]] std::vector<std::string> const& writes() const noexcept { return _writes; }

    /// @brief What the host was asked, oldest first.
    /// @return It.
    [[nodiscard]] std::vector<std::string> const& asked() const noexcept { return _host.log; }

    /// @brief What is wrong with a run whatever the other run did, one line each: a write under another person's name
    ///        or against another instance than its body names, and work that never ended.
    /// @return The faults.
    [[nodiscard]] std::vector<std::string> const& faults() const noexcept { return _faults; }

    /// @brief What the screen shows and whether it is pending, without the widgets' numbers, which count what was
    /// built
    ///        before them.
    /// @return It.
    [[nodiscard]] std::string shown() {
        std::string out;
        bool number = false;
        for (char const character : _h.backend.dump()) {
            number = character == '#' || (number && character >= '0' && character <= '9');
            if (!number) {
                out += character;
            }
        }
        if (_screen != nullptr && _h.runtime.untracked([this] { return _screen->pending(); })) {
            out += "\npending";
        }
        return out;
    }

    /// @brief Adds what only the end of a run tells to `faults()`.
    void check() {
        std::size_t open = 0;
        for (auto const& call : _h.dispatcher.calls) {
            open += call.answered || call.options.stop.stop_requested() ? 0U : 1U;
        }
        if (open > 0) {
            _faults.push_back(std::format("{} calls were never answered", open));
        }
        if (!_h.session.callsInFlight()->empty()) {
            _faults.emplace_back("the session still holds the channel of a settled call");
        }
        if (_person == "bob" && shown().contains("ann")) {
            _faults.emplace_back("the new person sees what was read for the last one");
        }
    }

private:
    struct Record {
        std::string name;
        std::string note;
    };

    // What only the application can do; each answer it owes is held as a server's is.
    struct Host final : InterpreterHost {
        TimingRig* rig = nullptr;
        std::vector<std::string> log;

        template <typename Done>
        void owe(Done done, Value value) {
            rig->owe([done = std::move(done), value = std::move(value)](Answer answer) {
                if (answer == Answer::Done) {
                    done(value);
                } else {
                    done(std::unexpected{std::string{nameOf(answer)}});
                }
            });
        }

        bool navigate(NavigateRequest const& request, std::function<void(Value)> result,
                      std::function<void()> cancel) override {
            log.push_back("navigate " + request.screen + " " + valueToJsonText(Value{request.params}));
            if (result) {
                rig->owe([result = std::move(result), cancel = std::move(cancel)](Answer answer) {
                    if (answer == Answer::Done) {
                        result(Value{"picked"});
                    } else if (cancel) {
                        cancel();
                    }
                });
            }
            return true;
        }
        bool closeSelf(std::string const& screen, std::optional<Value> result) override {
            log.push_back("close " + screen + " " + valueToJsonText(result.value_or(Value{})));
            return true;
        }
        bool hostCommand(std::string const& name, Value const& args) override {
            log.push_back("host " + name + " " + valueToJsonText(args));
            return true;
        }
        bool switchBackend(std::string const& name,
                           std::function<void(std::expected<void, std::string>)> done) override {
            log.push_back("switchBackend " + name);
            rig->owe([done = std::move(done)](Answer answer) {
                if (answer == Answer::Done) {
                    done({});
                } else {
                    done(std::unexpected{std::string{nameOf(answer)}});
                }
            });
            return true;
        }
        void resetPrefs(std::string const& screen, std::string const& point) override {
            log.push_back("resetPrefs " + screen + " " + point);
        }
        void setLocale(std::string const& locale) override { log.push_back("setLocale " + locale); }
        bool notify(std::string const& text, std::string const& role) override {
            log.push_back("notify " + role + " " + text);
            return true;
        }
        bool signIn(Value const& reply) override {
            log.push_back("signIn " + valueToJsonText(reply));
            rig->_left = true;
            return true;
        }
        void signOut() override {
            log.emplace_back("signOut");
            rig->_left = true;
        }
        bool upload(Value const& file, std::function<void(Value)> /*progress*/,
                    std::function<void(std::expected<Value, std::string>)> done) override {
            log.push_back("upload " + valueToJsonText(file));
            owe(std::move(done), Value{"file:1"});
            return true;
        }
        bool download(Value const& file, std::string const& option, Value const& /*name*/,
                      std::function<void(std::expected<Value, std::string>)> done) override {
            log.push_back("download " + valueToJsonText(file) + " " + option);
            owe(std::move(done), Value{"blob:1"});
            return true;
        }
        bool readFile(Value const& file, std::size_t /*maxBytes*/,
                      std::function<void(std::expected<InlineFile, std::string>)> done) override {
            log.push_back("readFile " + valueToJsonText(file));
            rig->owe([done = std::move(done)](Answer answer) {
                if (answer == Answer::Done) {
                    done(InlineFile{.name = "a.csv", .mediaType = "text/csv", .bytes = "abc"});
                } else {
                    done(std::unexpected{std::string{nameOf(answer)}});
                }
            });
            return true;
        }
        bool saveFile(InlineFile const& file, std::string const& option,
                      std::function<void(std::expected<Value, std::string>)> done) override {
            log.push_back("saveFile " + file.name + " " + option);
            owe(std::move(done), Value{});
            return true;
        }
    };

    void mount() {
        _screen = nullptr;
        auto mounted = _interpreter.mount(loadOrFail(_document, _h.session.options().catalog), {}, _h.backend, {});
        if (!mounted) {
            FAIL(mounted.error().message());
        }
        _screen = std::move(*mounted);
        settle();
        if (int const* const table = tableShown()) {
            _h.backend.scrollTable(*table, 0, 3);
            settle();
        }
    }

    [[nodiscard]] int const* tableShown() {
        auto const found = _h.backend.find("Table", "testId", "t");
        if (!found) {
            return nullptr;
        }
        _table = *found;
        return &_table;
    }

    // Holds an answer while a gesture runs, else gives it.
    void owe(std::function<void(Answer)> answer) {
        if (_holding) {
            _held.emplace_back([answer = std::move(answer), how = _answer] { answer(how); });
        } else {
            answer(Answer::Done);
        }
    }

    // The server tells everyone who watches a record that it changed.
    void tell(std::string record) {
        wire::ChangesBody body;
        body.records.push_back(effects::RecordChange{.record = std::move(record), .keys = std::nullopt});
        _h.session.applyChanges(body);
    }

    void declareActions() {
        ActionRecordInfo const row{.record = "Rig_Row", .keyField = "id", .paths = {""}};
        auto const writes = std::vector<ActionEffect>{ActionEffect{.kind = "updates", .record = "Rig_Row"},
                                                      ActionEffect{.kind = "changesInstance", .record = std::nullopt}};
        std::string const model = "Lims_SampleModel";
        auto const add = [this](std::string id, std::string schema, ActionInfo info) {
            addAction(_h, std::move(id), std::move(schema), std::move(info));
        };
        add("Rig_Record", "{}", ActionInfo{.modelType = model, .records = {row}});
        add("Rig_Broken", "{}", ActionInfo{.modelType = "Lims_ClientModel"});
        add("Rig_Rows", "{}", ActionInfo{.modelType = "Lims_ClientModel", .records = {row}});
        for (char const* const id : {"Rig_Save", "Rig_Sign"}) {
            add(id, "{}", ActionInfo{.modelType = model, .effects = writes, .records = {row}});
        }
        add("Rig_Login", "{}", ActionInfo{.modelType = "Lims_ClientModel", .effects = writes, .records = {row}});
        add("Rig_Form",
            R"({"type":"object","title":"Record","properties":{
                "for":{"type":"integer","title":"For","x-order":0},
                "name":{"type":["string","null"],"title":"Name","x-order":1},
                "note":{"type":["string","null"],"title":"Note","x-order":2}},"required":["for"]})",
            ActionInfo{.modelType = model, .effects = writes, .records = {row}});
        add("Rig_Sheet",
            R"({"type":"object","title":"Sheet","properties":{
                "for":{"type":"integer","title":"For","x-order":0},
                "lines":{"type":"array","title":"Lines","x-order":1,"items":{"type":"object","properties":{
                    "text":{"type":["string","null"],"title":"Text","x-order":0}}}}},"required":["for"]})",
            ActionInfo{.modelType = model, .effects = writes, .records = {row}});
        auto const itemWrites =
            std::vector<ActionEffect>{ActionEffect{.kind = "changesInstance", .record = std::nullopt}};
        add("Rig_Items", "{}", ActionInfo{.modelType = model});
        add("Rig_Item",
            R"({"type":"object","title":"Item","properties":{
                "item":{"type":"integer","title":"Item","x-order":0},
                "name":{"type":["string","null"],"title":"Name","x-order":1}},"required":["item"]})",
            ActionInfo{.modelType = model, .effects = itemWrites});
        add("Rig_Drop",
            R"({"type":"object","title":"Drop","properties":{
                "item":{"type":"integer","title":"Item","x-order":0}},"required":["item"]})",
            ActionInfo{.modelType = model, .effects = itemWrites});
        addView(_h, "Rig_Items", R"({"v-kind":"collection","v-title":"Items","v-query":"Rig_Items","v-rowKey":"id",
            "v-columns":[{"field":"id","label":"ID","kind":"integer","v-hidden":true},{"field":"name","label":"Name"}],
            "v-rowAction":{"action":"Rig_Item","bind":{"item":"id"}},
            "v-actions":[{"action":"Rig_Drop","label":"Drop","bind":{"item":"id"},"confirm":true}]})");
        table_model_support::addEditActions(_h);
        addAction(_h, "Lims_TagRows", std::string{table_model_support::kSelectionSchema},
                  table_model_support::samplesAction());
        _h.session.setPermitted({"Rig_Record", "Rig_Rows", "Rig_Save", "Rig_Sign", "Rig_Login", "Rig_Form",
                                 "Rig_Sheet", "Rig_Items", "Rig_Item", "Rig_Drop", "Lims_EditSpecimenCount",
                                 "Lims_EditSpecimenRow", "Lims_TagRows", "Lims_CaptureConcentration",
                                 "Lims_ConfirmSample"});
    }

    // Does what the call at @p index asks, and answers it or holds the answer.
    void serve(std::size_t index) {
        ScriptedDispatcher::Call const& call = _h.dispatcher.calls.at(index);
        bool const reads = call.action == "Rig_Record" || call.action == "Rig_Rows" || call.action == "Rig_Items" ||
                           call.action.starts_with("Table.");
        // A read that always fails, for what a boundary shows then.
        bool const broken = call.action == "Rig_Broken";
        Answer const given = _holding ? _answer : Answer::Done;
        Answer const answer = broken ? Answer::Refused : given;
        std::string reply;
        if (reads) {
            reply = read(call);
        } else if (answer != Answer::Refused) {
            reply = write(call);
            // Before the reply, as an event is that the server sends while it still answers.
            tell(call.action.starts_with("Lims_") ? "Lims_SampleModel.samples" : "Rig_Row");
        }
        auto give = [this, index, answer, reads, reply = std::move(reply)] {
            auto& open = _h.dispatcher.calls.at(index);
            if (open.answered) {
                return;
            }
            if (answer == Answer::Lost) {
                _h.dispatcher.failWith(index, std::make_exception_ptr(backend::DisconnectedError{}));
            } else if (answer == Answer::Refused && !reads) {
                _h.dispatcher.failWith(
                    index, std::make_exception_ptr(model::ActionRefusal{"rig.refused", {}, "the server refused"}));
            } else {
                _h.dispatcher.reply(index, reply);
            }
        };
        if (_holding) {
            _held.emplace_back(std::move(give));
        } else {
            give();
        }
    }

    [[nodiscard]] static std::int64_t instanceOf(ScriptedDispatcher::Call const& call) {
        return call.instanceKey.empty() ? 1 : std::stoll(call.instanceKey);
    }

    [[nodiscard]] std::string recordJson(std::int64_t id) const {
        Record const& record = _records.at(id);
        return std::format(R"({{"id":{},"for":{},"name":"{}","note":"{}","by":"{}"}})", id, id, record.name,
                           record.note, _person);
    }

    [[nodiscard]] std::string read(ScriptedDispatcher::Call const& call) const {
        std::int64_t const instance = instanceOf(call);
        std::string list;
        auto const append = [&list](std::string const& entry) { list += (list.empty() ? "" : ",") + entry; };
        if (call.action == "Rig_Rows") {
            for (std::int64_t const id : _rows) {
                append(recordJson(id));
            }
            return "[" + list + "]";
        }
        if (call.action == "Rig_Items") {
            for (auto const& [id, name] : _items.at(instance)) {
                append(std::format(R"({{"id":{},"name":"{}"}})", id, name));
            }
            return R"({"rows":[)" + list + "]}";
        }
        if (call.action == "Table.samples.describe") {
            return describeJson(table_model_support::editDescription());
        }
        if (call.action == "Table.samples") {
            return page(call.body, _cells.at(instance));
        }
        return recordJson(instance);
    }

    // Runs a write, keeps it in `writes()` and returns its reply.
    std::string write(ScriptedDispatcher::Call const& call) {
        std::int64_t const instance = instanceOf(call);
        _writes.push_back(std::format("{} {} {} {}", _person, call.instanceKey, call.action, call.body));
        Value const body = value(call.body);
        if (_person != "ann") {
            _faults.push_back("sent under the name of the person who signed in since: " + _writes.back());
        }
        if (Value const* const named = body.field("for");
            named != nullptr && (named->asInt() == nullptr || *named->asInt() != instance)) {
            _faults.push_back("the body names another record than the instance it went to: " + _writes.back());
        }
        auto const text = [&body](std::string_view member) -> std::optional<std::string> {
            Value const* const found = body.field(member);
            return found == nullptr || found->asString() == nullptr ? std::nullopt : std::optional{*found->asString()};
        };
        if (call.action == "Rig_Item") {
            _items.at(instance).at(*body.field("item")->asInt()) = text("name").value_or("");
            return "{}";
        }
        if (call.action == "Rig_Drop") {
            _items.at(instance).erase(*body.field("item")->asInt());
            return "{}";
        }
        if (call.action.starts_with("Lims_EditSpecimen")) {
            std::int64_t const key = *body.field("key")->asInt();
            auto& row = _cells.at(instance).at(key);
            if (Value const* const count = body.field("value"); count != nullptr) {
                row.insert_or_assign("count", table::Cell{*count->asInt()});
            }
            if (Value const* const values = body.field("values"); values != nullptr) {
                for (auto const& [member, cell] : *values->asRecord()) {
                    row.insert_or_assign(member == "remarkText" ? "remark" : member, table::Cell{*cell.asString()});
                }
            }
            return std::format(R"({{"rows":{{"rows":[{{"key":{}}}]}}}})", key);
        }
        if (call.action.starts_with("Lims_")) {
            return R"({"rows":{"rows":[]}})";
        }
        Record& record = _records.at(instance);
        record.name = text("name").value_or(record.name);
        record.note = text("note").value_or(record.note);
        return recordJson(instance);
    }

    [[nodiscard]] static std::string page(std::string const& body,
                                          std::map<std::int64_t, table_model_support::CompanionRow> const& rows) {
        auto const json = parseJson(body);
        REQUIRE(json.has_value());
        table::TableQuery query;
        REQUIRE_FALSE(glz::read<glz::opts{.error_on_unknown_keys = false}>(
            query, glz::write_json(std::get<Json::object_t>(json->data).at("query")).value_or("")));
        table::TableDescription const description = table_model_support::editDescription();
        std::vector<table::ColumnInfo> const infos = table::columnInfos(description);
        table::VectorSource source{infos};
        std::vector<table::RowId> keys;
        std::vector<std::vector<table::Cell>> cells;
        for (auto const& [key, row] : rows) {
            keys.emplace_back(key);
            auto& one = cells.emplace_back();
            for (table::ColumnInfo const& info : infos) {
                one.push_back(row.find(info.id)->second);
            }
        }
        source.setRows(std::move(keys), std::move(cells));
        auto const answered = table::apply(source, query, {});
        REQUIRE(answered.has_value());
        auto const snapshot = source.snapshot();
        table::GenericPage out;
        out.revision = description.revision;
        out.columns = query.columns.value_or(std::vector<std::string>{"id", "name", "count", "label", "remark"});
        out.total = answered->total;
        out.offset = answered->offset;
        out.indices = answered->indices;
        out.unmatched = answered->unmatched;
        for (std::size_t const at : answered->rows) {
            out.keys.push_back(snapshot->rowId(at));
            table::GenericRow row;
            for (std::string const& column : out.columns) {
                row.push_back(snapshot->cell(at, table::detail::findColumn(infos, column).value()));
            }
            out.rows.push_back(std::move(row));
        }
        return glz::write_json(out).value_or("");
    }

    Answer _answer;
    std::string _person = "ann";
    std::map<std::int64_t, Record> _records;
    std::vector<std::int64_t> _rows;
    std::map<std::int64_t, std::map<std::int64_t, std::string>> _items;
    std::map<std::int64_t, std::map<std::int64_t, table_model_support::CompanionRow>> _cells;
    std::vector<std::string> _writes;
    std::vector<std::string> _faults;
    std::string _document;
    TableHarness _h;
    Host _host;
    Interpreter _interpreter{_h.session, _h.dispatcher, InterpreterOptions{.host = &_host, .diagnostics = {}}};
    std::vector<std::function<void()>> _held;
    std::size_t _seen = 0;
    bool _holding = false;
    bool _left = false;  // a command signed in or out, so the application opens its screens anew
    int _table = 0;
    std::unique_ptr<Screen> _screen;
};

/// @brief A command, an edit or a save of the rig: a screen, and the gesture whose answer is held.
struct TimedOperation {
    /// @brief Its name, unique in the list.
    std::string name;
    /// @brief Members of the document beside the rig's own, such as `onClose`, each followed by a comma.
    std::string members;
    /// @brief The `queries` beside the rig's own, each after a comma.
    std::string queries;
    /// @brief The `mutations`, each but the last followed by a comma.
    std::string mutations;
    /// @brief The nodes under the rig's own.
    std::string view;
    /// @brief The gesture.
    std::function<void(TimingRig&)> start;
    /// @brief What a later write or request to the host waits for the screen to ask: it goes out only after the held
    ///        answer, so a screen that closed, or passed to another person, does not make it.
    bool continues = false;
};

/// @brief The document of an operation: the record `id` names with its values shown, the list of records with a button
///        that saves each from its own row, and what the operation adds.
/// @param operation The operation.
/// @return The document.
inline std::string documentOf(TimedOperation const& operation) {
    return R"({"vocab":"ui/1","id":"rig",)" + operation.members +
           R"("state":{"id":{"init":1},"said":{"type":"string","init":"-"}},
      "models":{"sample":{"type":"Lims_SampleModel","instance":{"ref":"id"}},"lab":{"type":"Lims_ClientModel"}},
      "queries":{"record":{"model":"sample","action":"Rig_Record"},"rows":{"model":"lab","action":"Rig_Rows"})" +
           operation.queries + R"(},
      "mutations":{)" +
           operation.mutations + R"(},
      "view":{"kind":"column","children":[
        {"kind":"button","testId":"go-1","label":"1","onClick":{"set":"id","value":1}},
        {"kind":"button","testId":"go-2","label":"2","onClick":{"set":"id","value":2}},
        {"kind":"text","testId":"name","text":{"ref":"record.name"}},
        {"kind":"text","testId":"note","text":{"ref":"record.note"}},
        {"kind":"text","testId":"by","text":{"ref":"record.by"}},
        {"kind":"text","testId":"said","text":{"ref":"said"}},
        {"kind":"forEach","rows":{"ref":"rows"},"key":{"row":"id"},"children":[
          {"kind":"text","text":{"row":"name"}}]},
        )" +
           operation.view + "]}}";
}

/// @brief How one run of an operation ended.
struct TimedRun {
    /// @brief The writes, sorted: which of two calls the server saw first is not what is compared.
    std::vector<std::string> writes;
    /// @brief What the host was asked, sorted.
    std::vector<std::string> asked;
    /// @brief The screen.
    std::string shown;
    /// @brief `TimingRig::faults()`.
    std::vector<std::string> faults;
    /// @brief How many answers were held.
    std::size_t held = 0;
};

/// @brief One case: how the held calls end, and in which order.
struct TimedCase {
    Meanwhile change = Meanwhile::OtherRecord;
    Answer answer = Answer::Done;
    Release release = Release::OldestFirst;
};

/// @brief Runs an operation with a change after its answers, or while they are held.
/// @param operation   The operation.
/// @param timed       The case.
/// @param overlapping Whether the change comes first.
/// @return How it ended.
inline TimedRun play(TimedOperation const& operation, TimedCase const& timed, bool overlapping) {
    TimingRig rig{timed.answer};
    rig.open(documentOf(operation));
    rig.hold([&] { operation.start(rig); });
    TimedRun out;
    out.held = rig.held();
    if (overlapping) {
        rig.make(timed.change);
        rig.release(timed.release);
    } else {
        rig.release(timed.release);
        rig.make(timed.change);
    }
    if (timed.answer == Answer::Lost && timed.change != Meanwhile::Reconnected) {
        rig.make(Meanwhile::Reconnected);
    }
    rig.finish(timed.change);
    rig.check();
    out.writes = rig.writes();
    out.asked = rig.asked();
    std::ranges::sort(out.writes);
    std::ranges::sort(out.asked);
    out.shown = rig.shown();
    out.faults = rig.faults();
    return out;
}

/// @brief The lines of @p left and @p right that differ, for a failure's text.
/// @param left  One text.
/// @param right The other.
/// @return The lines only one of them has, `-` before the first's and `+` before the second's.
inline std::string differenceOf(std::string const& left, std::string const& right) {
    auto const linesOf = [](std::string const& text) {
        std::vector<std::string> lines;
        std::size_t at = 0;
        while (at < text.size()) {
            std::size_t const end = std::min(text.find('\n', at), text.size());
            lines.push_back(text.substr(at, end - at));
            at = end + 1;
        }
        return lines;
    };
    auto const before = linesOf(left);
    auto const after = linesOf(right);
    std::string out;
    for (std::string const& line : before) {
        if (std::ranges::count(before, line) > std::ranges::count(after, line)) {
            out += "- " + line + "\n";
        }
    }
    for (std::string const& line : after) {
        if (std::ranges::count(after, line) > std::ranges::count(before, line)) {
            out += "+ " + line + "\n";
        }
    }
    return out.empty() && left != right ? "the same lines in another order\n" : out;
}

/// @brief What the held answer changed: every way the two runs of a case ended differently, and every fault of either.
/// @param operation The operation.
/// @param timed     The case.
/// @return One paragraph per difference; empty when the timing changed nothing.
inline std::string timingFaults(TimedOperation const& operation, TimedCase const& timed) {
    TimedRun const calm = play(operation, timed, false);
    TimedRun const raced = play(operation, timed, true);
    std::string out;
    if (raced.held == 0) {
        out += "nothing was held, so nothing was tested\n";
    }
    for (std::string const& fault : raced.faults) {
        out += fault + "\n";
    }
    for (std::string const& fault : calm.faults) {
        // A run answered before the change breaks nothing by its timing: the operation itself is wrong.
        out += "without any overlap: " + fault + "\n";
    }
    // A screen that is gone asks for nothing more; what it asked before stands.
    bool const cut =
        operation.continues && (timed.change == Meanwhile::PageClosed || timed.change == Meanwhile::PageReopened);
    bool const mayStop = cut || timed.change == Meanwhile::OtherPerson;
    auto const compare = [&](std::string_view what, std::vector<std::string> const& before,
                             std::vector<std::string> const& after) {
        bool const agree = mayStop ? std::ranges::includes(before, after) : before == after;
        if (agree) {
            return;
        }
        out += std::format("{}:\n", what);
        for (std::string const& line : before) {
            out += "  answered first: " + line + "\n";
        }
        for (std::string const& line : after) {
            out += "  answered last:  " + line + "\n";
        }
    };
    compare("the server ran other writes", calm.writes, raced.writes);
    compare("the host was asked for other things", calm.asked, raced.asked);
    // Where a later write may be missing, the screen that shows its result may differ with it.
    if (!(mayStop && calm.writes != raced.writes) && calm.shown != raced.shown) {
        out += "the screen ends otherwise:\n" + differenceOf(calm.shown, raced.shown);
    }
    return out;
}

}  // namespace morph::ui::testing
