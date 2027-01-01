// SPDX-License-Identifier: Apache-2.0

// A seeded user, server and host for any screen: `RandomUse` mounts a document and then, step by step, answers one of
// its calls, moves the clock, or uses one of its widgets, all from one seed. A model table is answered by the table
// engine over a few rows; any other action by rows of every shape, or a failure.

#pragma once

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <glaze/glaze.hpp>
#include <iterator>
#include <map>
#include <memory>
#include <morph/core/registry.hpp>
#include <morph/table/data_source.hpp>
#include <morph/table/description.hpp>
#include <morph/table/state_store.hpp>
#include <morph/ui/interpreter.hpp>
#include <morph/ui/testing/recording_backend.hpp>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "ui_table_support.hpp"

namespace morph::ui::testing {

/// @brief A seeded choice. It takes remainders, since a standard distribution differs between implementations.
class Dice {
public:
    explicit Dice(std::uint32_t seed) : _engine{seed} {}

    /// @brief A number below a bound.
    /// @param bound The bound; 0 gives 0.
    /// @return It.
    std::size_t below(std::size_t bound) { return bound == 0 ? 0 : _engine() % bound; }

    /// @brief Whether one in @p times came up.
    /// @param times How rare it is.
    /// @return It.
    bool once(std::size_t times) { return below(times) == 0; }

    /// @brief One of some items.
    /// @param items The items, at least one.
    /// @return It.
    template <typename Items>
    auto const& of(Items const& items) {
        return *std::next(std::begin(items), static_cast<std::ptrdiff_t>(below(std::size(items))));
    }

private:
    std::mt19937 _engine;
};

/// @brief The table a screen's model tables read, `samples` of `Lims_SampleModel`, served by the table engine.
class RandomTable {
public:
    /// @brief A table that can do more or less than another, as one served by another server.
    /// @param dice What it can do.
    explicit RandomTable(Dice& dice) {
        table::TableDescription d;
        d.id = "samples";
        d.label = "Samples";
        d.key = "id";
        using table::ColumnKind;
        auto const add = [&d](std::string id, ColumnKind kind) -> table::TableColumn& {
            table::TableColumn column;
            column.label = "The " + id;
            column.info = table::ColumnInfo{.id = std::move(id), .kind = kind};
            return d.columns.emplace_back(std::move(column));
        };
        add("id", ColumnKind::Integer);
        add("name", ColumnKind::Text);
        table::TableColumn& mass = add("mass", ColumnKind::Decimal);
        mass.display = {.decimals = 2, .rounding = table::Rounding::HalfUp, .grouping = true, .unit = "kg"};
        mass.tone = "massTone";
        mass.tooltip = "massTip";
        add("count", ColumnKind::Integer).edit = table::EditInfo{.action = "Lims_EditSpecimenCount"};
        add("label", ColumnKind::Text).edit =
            table::EditInfo{.action = "Lims_EditSpecimenRow", .member = "label", .readonly = "frozen"};
        add("remark", ColumnKind::Text).edit =
            table::EditInfo{.action = "Lims_EditSpecimenRow", .member = "remarkText"};
        add("on", ColumnKind::Date);
        add("done", ColumnKind::Bool);
        add("weight", ColumnKind::Measure).info.dimensions = {"mass"};
        add("massTone", ColumnKind::Text).shown = false;
        add("massTip", ColumnKind::Text).shown = false;
        add("lockedBy", ColumnKind::Text).shown = false;
        add("frozen", ColumnKind::Bool).shown = false;
        d.rowLock = "lockedBy";
        d.units = {
            table::UnitInfo{
                .id = "g", .symbol = "g", .dimension = "mass", .toBase = *table::parseDecimal("0.001"), .decimals = 0},
            table::UnitInfo{
                .id = "kg", .symbol = "kg", .dimension = "mass", .toBase = *table::parseDecimal("1"), .decimals = 3}};
        d.groups = {{.id = "words", .label = "Words", .columns = {"name", "label", "remark"}}};
        if (dice.once(3)) {
            d.bands = {{.label = "About", .unit = {}, .columns = {"name", "mass"}, .bands = {}}};
        }
        d.capabilities.keys = !dice.once(8);
        d.capabilities.distinct = !dice.once(8);
        _served.limits.maxSortKeys = dice.once(6) ? 1 : 8;
        auto const cap = [&dice](std::uint32_t bound) -> std::optional<std::uint32_t> {
            return dice.once(6) ? std::optional{bound} : std::nullopt;
        };
        d.capabilities.maxLimit = cap(5);
        d.capabilities.maxColumns = cap(4);
        d.capabilities.maxKeys = cap(3);
        d.capabilities.maxRetained = cap(2);
        d.columns[5].filterable = !dice.once(4);
        d.columns[6].sortable = !dice.once(4);
        _served.description = std::move(d);
        _served.services.units = table::registryOf(_served.description).value();
        auto const gram = _served.services.units->find("g");
        REQUIRE(gram.has_value());
        for (std::int64_t row = 0; row < kRows; ++row) {
            _keys.emplace_back(row);
            _cells.push_back(
                {table::Cell{row}, row % 5 == 4 ? table::Cell{} : table::Cell{"n" + std::to_string(row % 7)},
                 table::Cell{math::Rational{(row * 37) % 11, math::DecimalPlaces{1}}}, table::Cell{row % 6},
                 table::Cell{"L" + std::to_string(row)}, row % 3 == 0 ? table::Cell{} : table::Cell{std::string{"R"}},
                 table::Cell{19000 + (row * 9)}, table::Cell{row % 2 == 0},
                 table::Cell{table::Measure{.amount = math::Rational{row, math::DecimalPlaces{0}}, .unit = *gram}},
                 table::Cell{std::string{row % 4 == 0 ? "warn" : ""}},
                 table::Cell{std::string{row % 4 == 0 ? "High" : ""}}, table::Cell{std::string{row == 3 ? "ann" : ""}},
                 table::Cell{row == 5}});
        }
        serve();
        // A description the engine refuses answers no query, and every use would see an empty table.
        auto const first = page(R"({"query":{}})");
        INFO((first ? std::string{} : first.error()));
        REQUIRE(first.has_value());
    }

    /// @brief The reply to a describe request.
    /// @return The description's JSON.
    [[nodiscard]] std::string describe() const {
        return glz::write_json(table::servedDescription(_served).value()).value_or("");
    }

    /// @brief The reply to a query.
    /// @param body The call's body, `{"query": …}`.
    /// @return The page's JSON; the engine's refusal otherwise.
    [[nodiscard]] std::expected<std::string, std::string> page(std::string const& body) const {
        auto const json = parseJson(body);
        if (!json) {
            return std::unexpected(json.error());
        }
        auto const* const fields = std::get_if<Json::object_t>(&json->data);
        table::TableQuery query;
        if (fields == nullptr || !fields->contains("query") ||
            glz::read<glz::opts{.error_on_unknown_keys = false}>(query,
                                                                 glz::write_json(fields->at("query")).value_or(""))) {
            return std::unexpected("no query");
        }
        auto answer = table::detail::answerQuery(_served, query);
        if (!answer) {
            return std::unexpected(answer.error().message);
        }
        return glz::write_json(*answer).value_or("");
    }

    /// @brief Changes a cell or two, as someone else's edit, or an edit of the screen, does.
    /// @param dice What to change.
    /// @param body The body of the action that asked for it; empty for someone else's edit.
    /// @return The rows' keys as the reply of an action that updates the table.
    std::string change(Dice& dice, std::string_view body = {}) {
        std::string rows;
        // The row an edit names is saved, refused, or saved under another key.
        std::string failed = dice.once(4) ? R"({"key":2,"message":"it is locked"})" : "";
        if (std::size_t const at = body.find(R"("key":)"); at != std::string_view::npos) {
            std::string const asked{body.substr(at + 6, body.find_first_of(",}", at) - at - 6)};
            std::size_t const how = dice.below(5);
            if (how == 0) {
                failed = R"({"key":)" + asked + R"(,"message":"it is locked"})";
            } else if (how == 1) {
                rows = R"({"key":7,"from":)" + asked + "}";
            } else {
                rows = R"({"key":)" + asked + "}";
            }
        }
        for (std::size_t left = 1 + dice.below(2); left > 0; --left) {
            std::size_t const row = dice.below(_cells.size());
            _cells[row][3] = table::Cell{static_cast<std::int64_t>(dice.below(9))};
            _cells[row][4] = table::Cell{"L" + std::to_string(dice.below(9))};
            rows += (rows.empty() ? "" : ",") + std::string{R"({"key":)"} + std::to_string(row) + "}";
        }
        serve();
        return R"({"rows":{"rows":[)" + rows + R"(],"failed":[)" + failed + "]}}";
    }

private:
    static constexpr std::int64_t kRows = 23;

    void serve() {
        auto source = std::make_shared<table::VectorSource>(table::columnInfos(_served.description));
        source->setRows(_keys, _cells);
        source->setGroups(_served.description.groups);
        _served.source = std::move(source);
    }

    table::ServedTable _served;
    std::vector<table::RowId> _keys;
    std::vector<std::vector<table::Cell>> _cells;
};

/// @brief Adds the actions that take or edit rows of `samples` to a harness's catalog; before the mount.
/// @param h The harness.
inline void addTableActions(TableHarness& h) {
    ActionInfo info;
    info.modelType = "Lims_SampleModel";
    info.effects = std::vector<ActionEffect>{{.kind = "updates", .record = "Lims_SampleModel.samples"}};
    info.records = {ActionRecordInfo{.record = "Lims_SampleModel.samples", .keyField = "key", .paths = {"rows.rows"}}};
    addAction(h, "Lims_TagRows",
              R"({"type":"object","properties":{)"
              R"("rows":{"type":"object","x-selectionOf":"Lims_SampleModel.samples"}}})",
              info);
    addAction(h, "Lims_TagRow", R"({"type":"object","properties":{"row":{"x-rowOf":"Lims_SampleModel.samples"}}})",
              info);
    addAction(h, "Lims_EditSpecimenCount",
              R"({"type":"object","x-cellEditOf":"Lims_SampleModel.samples","properties":)"
              R"({"key":{"type":"integer"},"value":{"type":"integer","maximum":10}},"required":["key","value"]})",
              info);
    addAction(h, "Lims_EditSpecimenRow",
              R"({"type":"object","x-rowEditOf":"Lims_SampleModel.samples","properties":)"
              R"({"key":{"type":"integer"},"values":{"type":"object","properties":)"
              R"({"label":{"type":["string","null"]},"remarkText":{"type":["string","null"]}}}},)"
              R"("required":["key"]})",
              info);
}

/// @brief One use of one document.
class RandomUse {
public:
    /// @brief A use that does not mount anything yet.
    /// @param seed What every choice comes from.
    explicit RandomUse(std::uint32_t seed)
        : _dice{seed}, _harness{std::make_shared<table::MemoryTableStateStore>(storeExecutor())} {
        _host.backends = {"other"};
        _host.commands = {"ping"};
        _harness.backend.loadsComponents({"lims/plate", "gauge"});
        _harness.session.setPermitted(allPermitted());
        addTableActions(_harness);
    }

    /// @brief Mounts a document and uses it.
    /// @param text  The document.
    /// @param steps How many things happen.
    /// @return What the screen draws after them; nothing when the document does not load or mount.
    std::optional<std::string> play(std::string_view text, std::size_t steps) {
        auto loaded = loadDocumentText(text, LoadOptions{.catalog = _harness.session.options().catalog});
        if (!loaded) {
            return std::nullopt;
        }
        auto const document = std::make_shared<Document const>(std::move(*loaded));
        ValueRecord params;
        for (auto const& [name, type] : document->params) {
            params.insert_or_assign(name, paramOf(type));
        }
        auto screen = _interpreter.mount(document, params, _harness.backend, {});
        if (!screen) {
            return std::nullopt;
        }
        _screen = std::move(*screen);
        _harness.settle();
        for (std::size_t step = 0; step < steps; ++step) {
            std::size_t const what = _dice.below(20);
            if (what < 8) {
                answer();
            } else if (what < 10) {
                _harness.advance(std::chrono::milliseconds{50 + (100 * _dice.below(30))});
            } else if (what == 10) {
                aside();
            } else {
                gesture();
            }
            _harness.settle();
        }
        return _harness.backend.dump();
    }

    /// @brief Unmounts the screen, then answers what it still waited for and lets the caches expire.
    /// @return Whether anything of it is left: a widget, or a model.
    bool leaves() {
        _screen.reset();
        _harness.settle();
        bool left = !_harness.backend.dump().empty();
        while (answer()) {
            _harness.settle();
        }
        _host.onResult = nullptr;
        _host.onCancel = nullptr;
        _host.uploadProgress = nullptr;
        _host.uploadDone = nullptr;
        _host.downloadDone = nullptr;
        _host.readDone = nullptr;
        _host.fetches.clear();
        _harness.advance(std::chrono::hours{1});
        while (answer()) {
            _harness.settle();
        }
        _harness.advance(std::chrono::hours{1});
        left = left || !_harness.backend.dump().empty();
        // The fixture holds a channel of its own.
        return left || _harness.dispatcher.liveChannels() > 1;
    }

private:
    static constexpr std::array<std::string_view, 60> kFields{
        "id",    "name",    "code",     "label",   "value",       "concentration", "mass",    "note",     "status",
        "count", "kind",    "order",    "unit",    "flag",        "tag",           "weight",  "limit",    "level",
        "total", "content", "tone",     "open",    "title",       "place",         "locked",  "progress", "checked",
        "error", "date",    "position", "plate",   "sampleId",    "key",           "amount",  "low",      "high",
        "at",    "parent",  "parentId", "hasKids", "children",    "rows",          "items",   "picked",   "mode",
        "step",  "x",       "y",        "text",    "description", "enabled",       "visible", "mime",     "data",
        "color", "size",    "url",      "target",  "result",      "density"};
    static constexpr std::array<std::string_view, 24> kValues{"null",
                                                              "true",
                                                              "false",
                                                              "0",
                                                              "1",
                                                              "-7",
                                                              "42",
                                                              "1000000",
                                                              R"("")",
                                                              R"("A")",
                                                              R"("review")",
                                                              R"("approved")",
                                                              R"("ok")",
                                                              R"("two words")",
                                                              R"("2026-03-04")",
                                                              R"("2026-03-04T05:06:07Z")",
                                                              R"("#a04545")",
                                                              R"({"num":125,"den":100,"unit":"mg_per_L"})",
                                                              R"({"num":5,"den":1})",
                                                              "[]",
                                                              "{}",
                                                              "[1,2]",
                                                              "1.5",
                                                              R"("12.50")"};
    static constexpr std::array<std::string_view, 31> kKinds{
        "Button",      "TextInput", "Checkbox", "Select",  "Menu",   "Table",     "Tree",       "Tabs",
        "Panel",       "Dialog",    "Drawer",   "Popover", "Banner", "Badge",     "Slider",     "DateTimeInput",
        "Image",       "Splitter",  "DropZone", "Custom",  "Toast",  "Spotlight", "ColorInput", "FilePicker",
        "Collapsible", "Scroll",    "Stack",    "Text",    "Chart",  "KeyValue",  "PageRegion"};

    static std::set<std::string, std::less<>> allPermitted() {
        return {"Lims_CaptureConcentration", "Lims_ConfirmSample",   "Lims_DeleteSample", "Lims_EditSpecimenCount",
                "Lims_EditSpecimenRow",      "Lims_RecordSpecimens", "Lims_TagRow",       "Lims_TagRows"};
    }

    // The JSON text of one value: now and then of a kind the reader did not ask for.
    std::string anyValue(std::string_view field, std::size_t row) {
        if ((field == "id" || field == "key") && !_dice.once(12)) {
            return std::to_string(row + 1);
        }
        return std::string{_dice.of(kValues)};
    }

    // The JSON text of one record of the fields, some of them absent.
    std::string anyRecord(std::size_t row) {
        std::string text = "{";
        for (std::string_view const field : kFields) {
            if (field == "id" || field == "name" || !_dice.once(5)) {
                text += (text.size() == 1 ? "\"" : ",\"") + std::string{field} + "\":" + anyValue(field, row);
            }
        }
        return text + "}";
    }

    // The JSON text of a list of up to five records.
    std::string anyRows() {
        std::string text = "[";
        std::size_t const count = _dice.below(6);
        for (std::size_t row = 0; row < count; ++row) {
            text += (row == 0 ? "" : ",") + anyRecord(row);
        }
        return text + "]";
    }

    // A reply: a list, a record holding lists, or a bare value.
    std::string anyReply() {
        switch (_dice.below(8)) {
            case 0:
                return anyValue("value", 0);
            case 1:
                return anyRecord(0);
            case 2:
            case 3: {
                std::string const rows = anyRows();
                std::string text = "{";
                for (std::string_view const list : {"rows", "items", "limits", "log", "samples", "results"}) {
                    text += "\"" + std::string{list} + "\":" + rows + ",";
                }
                return text + R"("total":)" + std::to_string(_dice.below(9)) + R"(,"name":"N","header":{"rows":)" +
                       rows + "}}";
            }
            default:
                return anyRows();
        }
    }

    // A value of a param's type.
    Value paramOf(Type const& type) {
        if (type.optional && _dice.once(3)) {
            return Value{};
        }
        if (type.kind == TypeKind::Bool) {
            return Value{_dice.once(2)};
        }
        if (type.kind == TypeKind::Int || type.kind == TypeKind::Key) {
            return Value{static_cast<std::int64_t>(1 + _dice.below(4))};
        }
        if (type.kind == TypeKind::String) {
            return Value{_dice.of(std::array<std::string, 4>{"", "A", "review", "2"})};
        }
        if (type.kind == TypeKind::Record) {
            return Value{ValueRecord{{"id", Value{1}}, {"name", Value{"N"}}}};
        }
        if (type.kind == TypeKind::List) {
            return Value{ValueList{Value{1}, Value{2}}};
        }
        return Value{};
    }

    // Answers one waiting call, or fails it. False when none waits.
    bool answer() {
        std::vector<std::size_t> waiting;
        for (std::size_t index = 0; index < _harness.dispatcher.calls.size(); ++index) {
            if (!_harness.dispatcher.calls[index].answered) {
                waiting.push_back(index);
            }
        }
        if (waiting.empty()) {
            return false;
        }
        std::size_t const index = _dice.of(waiting);
        ScriptedDispatcher& dispatcher = _harness.dispatcher;
        std::string const action = dispatcher.calls[index].action;
        if (_dice.once(9)) {
            static std::array<std::string, 7> const kErrors{
                "error", "conflict", "notFound", "disabled", "offline", "denied", "morph.table.viewChanged"};
            dispatcher.fail(index, _dice.of(kErrors));
            // NOLINTNEXTLINE(bugprone-branch-clone): asked for before the kind of call, as the corpus drew it.
        } else if (_dice.once(25)) {
            dispatcher.reply(index, anyReply());
        } else if (action.starts_with("Table.") && action.ends_with(".describe")) {
            dispatcher.reply(index, _table.describe());
        } else if (action.starts_with("Table.")) {
            if (auto page = _table.page(dispatcher.calls[index].body)) {
                dispatcher.reply(index, std::move(*page));
            } else {
                dispatcher.failWithMessage(index, page.error());
            }
        } else if (action.starts_with("Lims_Tag") || action.starts_with("Lims_EditSpecimen")) {
            dispatcher.reply(index, _table.change(_dice, dispatcher.calls[index].body));
        } else {
            dispatcher.reply(index, anyReply());
        }
        return true;
    }

    // Something from outside the screen: the host answers, the server pushes, the window or the locale changes, or
    // the shell uses the screen's head.
    void aside() {
        auto const ended = [this]<typename Done>(std::function<void(std::expected<Done, std::string>)>& done,
                                                 Done value) {
            if (auto const run = std::exchange(done, nullptr)) {
                _dice.once(3) ? run(std::unexpected("the disk is full")) : run(std::move(value));
            }
        };
        switch (_dice.below(14)) {
            case 13: {
                std::set<std::string, std::less<>> permitted = allPermitted();
                if (_dice.once(2)) {
                    permitted.erase(std::next(permitted.begin(), static_cast<std::ptrdiff_t>(_dice.below(4))));
                }
                _harness.session.setPermitted(std::move(permitted));
                break;
            }
            case 0:
                ended(_host.uploadDone, Value{"ref-1"});
                break;
            case 1:
                ended(_host.downloadDone, Value{"/tmp/x"});
                break;
            case 2:
                ended(_host.readDone, InlineFile{.name = "a.txt", .mediaType = "text/plain", .bytes = "abc"});
                break;
            case 3:
                if (_host.uploadProgress) {
                    _host.uploadProgress(Value{static_cast<std::int64_t>(_dice.below(100))});
                }
                break;
            case 4:
                if (auto const run = std::exchange(_host.onResult, nullptr)) {
                    run(Value{ValueRecord{{"id", Value{2}}, {"name", Value{"two"}}}});
                }
                break;
            case 5:
                if (!_host.fetches.empty()) {
                    ended(_host.fetches.front().second,
                          InlineFile{.name = "p.png", .mediaType = "image/png", .bytes = "abc"});
                    _host.fetches.erase(_host.fetches.begin());
                }
                break;
            case 6:
                _harness.backend.setWidthClass(_dice.of(std::array<std::string, 3>{"compact", "medium", "expanded"}));
                break;
            case 7:
                _harness.session.setLocale(_dice.of(std::array<std::string, 3>{"en", "de", "fr"}));
                break;
            case 8:
                _harness.session.reconnected();
                break;
            case 9: {
                static_cast<void>(_table.change(_dice));
                wire::ChangesBody changes;
                for (std::string_view const record : {"Lims_SampleModel.samples", "T_Row", "Lims_Result"}) {
                    changes.records.push_back(
                        effects::RecordChange{.record = std::string{record}, .keys = std::nullopt});
                }
                _harness.session.applyChanges(changes);
                break;
            }
            case 10:
                if (auto const actions = _screen->actions(); !actions.empty()) {
                    _screen->runAction(_dice.of(actions).id);
                }
                break;
            case 11:
                if (auto const entries = _screen->menu(); !entries.empty()) {
                    _screen->chooseMenuEntry(_dice.of(entries).id);
                }
                break;
            default:
                if (auto const tools = _screen->tools(); !tools.empty()) {
                    std::string const tool = _dice.of(tools).id;
                    _screen->editTool(tool, Value{text()});
                    _screen->submitTool(tool);
                }
        }
    }

    // One gesture on one widget. What the widget cannot do the backend refuses with a `std::logic_error`, as a real
    // window has no such place to press.
    void gesture() {
        std::vector<std::pair<int, std::string_view>> widgets;
        for (std::string_view const kind : kKinds) {
            for (int const widget : _harness.backend.all(kind)) {
                widgets.emplace_back(widget, kind);
            }
        }
        if (widgets.empty()) {
            return;
        }
        // A copy: the gesture may remove the widget.
        auto const [widget, kind] = _dice.of(widgets);
        try {
            use(widget, kind, _dice.of(widgets).first);
        } catch (std::logic_error const& refused) {
            if (!std::string_view{refused.what()}.starts_with("RecordingBackend:")) {
                throw;
            }
        }
    }

    std::string text() {
        static std::array<std::string, 15> const kTexts{"",    "a",         "12.5",       "-3",         "review",
                                                        "n1",  "two words", "0",          "1e9",        "#f00",
                                                        "x,y", "1.005",     "2026-03-04", "04.03.2026", "\"q\""};
        return _dice.of(kTexts);
    }

    std::string chord() {
        static std::array<std::string, 34> const kChords{
            "Enter",      "Escape",    "Space",      "Up",        "Down",       "Left",        "Right",
            "Home",       "End",       "Delete",     "F2",        "Tab",        "Backspace",   "PageUp",
            "PageDown",   "Shift+Tab", "Shift+Down", "Shift+Up",  "Shift+Left", "Shift+Right", "Shift+Enter",
            "Alt+Enter",  "Ctrl+S",    "Ctrl+Z",     "Ctrl+A",    "Ctrl+C",     "Ctrl+V",      "Ctrl+D",
            "Ctrl+Enter", "Ctrl+Down", "Ctrl+Up",    "Ctrl+Home", "Ctrl+End",   "Shift+Space"};
        return _dice.of(kChords);
    }

    // Opens a cell, types, and leaves it, or goes on typing in the next; now and then something arrives meanwhile.
    void edits(int widget) {
        RecordingBackend& backend = _harness.backend;
        backend.clickCell(widget, _dice.below(5), _dice.below(9), _dice.once(2));
        _harness.settle();
        for (std::size_t left = 1 + _dice.below(4); left > 0; --left) {
            if (!backend.exists(widget)) {
                return;
            }
            if (!_dice.once(4)) {
                backend.typeInto(widget, text());
                _harness.settle();
            }
            if (_dice.once(4)) {
                answer();
                _harness.settle();
            }
            if (backend.exists(widget)) {
                static std::array<std::string, 6> const kLeave{"Enter", "Tab", "Escape", "Shift+Tab", "Down", "Enter"};
                backend.press(widget, _dice.once(3) ? chord() : _dice.of(kLeave));
                _harness.settle();
            }
        }
    }

    Key key() {
        std::size_t const row = _dice.below(6);
        return _dice.once(6) ? Key{std::string{"A"}} : Key{static_cast<std::int64_t>(row)};
    }

    DropPosition position() {
        return _dice.of(std::array{DropPosition::Before, DropPosition::Into, DropPosition::After});
    }

    // NOLINTNEXTLINE(readability-function-cognitive-complexity): one line per kind of widget
    void use(int widget, std::string_view kind, int other) {
        RecordingBackend& backend = _harness.backend;
        std::size_t const way = _dice.below(12);
        if (way == 0) {
            backend.press(widget, chord());
        } else if (way == 1) {
            backend.drag(widget, other, position());
        } else if (way == 2) {
            backend.hover(widget);
        } else if (kind == "Table") {
            useTable(widget);
        } else if (kind == "TextInput") {
            useInput(widget);
        } else if (kind == "Checkbox") {
            backend.toggle(widget);
        } else if (kind == "Select") {
            useSelect(widget);
        } else if (kind == "Menu") {
            std::vector<std::size_t> path{_dice.below(4)};
            if (_dice.once(3)) {
                path.push_back(_dice.below(3));
            }
            backend.chooseMenuEntry(widget, path);
        } else if (kind == "Tabs") {
            backend.chooseIndex(widget, _dice.below(3));
        } else if (kind == "Tree") {
            useTree(widget);
        } else if (kind == "Panel") {
            backend.collapse(widget, _dice.once(2));
        } else if (kind == "Dialog" || kind == "Drawer" || kind == "Popover" || kind == "Banner" || kind == "Badge") {
            backend.dismiss(widget);
        } else if (kind == "Slider") {
            auto const value = static_cast<std::int64_t>(_dice.below(11));
            _dice.once(2) ? backend.slide(widget, value) : backend.dragSlider(widget, value);
        } else if (kind == "DateTimeInput") {
            auto const hours = static_cast<std::int64_t>(_dice.below(500'000));
            backend.setDateTime(
                widget, _dice.once(3)
                            ? std::nullopt
                            : std::optional{time::Timestamp{time::DateTime{
                                  std::chrono::sys_time<std::chrono::milliseconds>{std::chrono::hours{hours}}}}});
        } else if (kind == "Image") {
            double const across = static_cast<double>(_dice.below(100)) / 100.0;
            switch (_dice.below(3)) {
                case 0:
                    backend.pressImage(widget, across, 0.5);
                    break;
                case 1:
                    backend.hoverImage(widget, _dice.once(4) ? std::nullopt : std::optional{std::pair{across, 0.5}});
                    break;
                default: {
                    static constexpr std::array<std::string_view, 8> kKeys{"Left", "Right", "Up",    "Down",
                                                                           "Home", "End",   "Enter", "Space"};
                    backend.pressImageKey(widget, kKeys.at(_dice.below(kKeys.size())));
                }
            }
        } else if (kind == "Splitter") {
            backend.resize(widget, {static_cast<int>(100 + _dice.below(200)), 200});
        } else if (kind == "DropZone") {
            backend.dropFiles(widget, {"/tmp/a.txt"});
        } else if (kind == "ColorInput") {
            _dice.once(3) ? backend.pickSwatch(widget, _dice.below(3))
                          : static_cast<void>(backend.typeColor(widget, text()));
        } else if (kind == "FilePicker") {
            backend.pick(widget, "/tmp/a.txt");
        } else if (kind == "Collapsible") {
            backend.expand(widget, _dice.once(2));
        } else if (kind == "Custom") {
            backend.raiseEvent(widget, _dice.of(std::array<std::string, 3>{"change", "select", "wellPicked"}),
                               _dice.of(std::array<std::string, 4>{"i:4", "s:A1", "{\"id\":2}", "b:true"}));
        } else {
            backend.click(widget);
        }
    }

    void useInput(int widget) {
        RecordingBackend& backend = _harness.backend;
        switch (_dice.below(6)) {
            case 0:
                backend.submit(widget, text());
                break;
            case 1:
                backend.commit(widget);
                break;
            case 2:
                backend.moveCursor(widget, _dice.below(3));
                break;
            default:
                backend.edit(widget, text());
        }
    }

    void useSelect(int widget) {
        RecordingBackend& backend = _harness.backend;
        if (_dice.once(5)) {
            backend.open(widget);
            return;
        }
        if (!backend.prop(widget, "search").empty() && _dice.once(3)) {
            backend.search(widget, text());
            return;
        }
        // The options are listed as `<key>:<label>,…`; most choices are of one the select has.
        std::string const options = backend.prop(widget, "options");
        for (auto number = static_cast<std::int64_t>(_dice.below(4)); number < 6; ++number) {
            if (options.contains("i:" + std::to_string(number) + ":")) {
                backend.choose(widget, Key{number});
                return;
            }
        }
        std::vector<std::string> texts;
        for (std::size_t at = options.find("s:"); at != std::string::npos; at = options.find("s:", at + 2)) {
            texts.push_back(options.substr(at + 2, options.find(':', at + 2) - at - 2));
        }
        backend.choose(widget, texts.empty() ? key() : Key{_dice.of(texts)});
    }

    void useTree(int widget) {
        RecordingBackend& backend = _harness.backend;
        switch (_dice.below(4)) {
            case 0:
                backend.pressTreeRow(widget, key());
                break;
            case 1:
                backend.toggleTreeRow(widget, key());
                break;
            default:
                backend.pressTreeKey(widget, static_cast<TreeKey>(_dice.below(12)));
        }
    }

    // NOLINTNEXTLINE(readability-function-cognitive-complexity): one case per gesture a table takes
    void useTable(int widget) {
        RecordingBackend& backend = _harness.backend;
        std::size_t const column = _dice.below(9);
        switch (_dice.below(31)) {
            case 0:
            case 1:
                backend.clickRow(widget, key(),
                                 _dice.of(std::array{RowClick::Only, RowClick::Toggle, RowClick::Range}));
                break;
            case 2:
                backend.clickHeader(widget, column, _dice.once(2) ? HeaderClick::Plain : HeaderClick::Shift);
                break;
            case 3:
            case 4:
                chooseSome(widget, column);
                break;
            case 5:
            case 6:
                chooseSome(widget, std::nullopt);
                break;
            case 7: {
                Key const row = key();
                if (auto const entries = backend.rightClickCell(widget, row, column); !entries.empty()) {
                    std::string const label = _dice.of(entries).label;
                    backend.chooseCellMenu(widget, row, column, {std::string_view{label}});
                }
                break;
            }
            case 8:
                backend.moveColumn(widget, column, _dice.below(8));
                break;
            case 9:
                backend.resizeColumn(widget, column, _dice.once(3) ? std::nullopt : std::optional{120});
                break;
            case 10:
            case 11:
                backend.clickFilter(widget, column);
                break;
            case 12:
                backend.clickGroupFilter(widget, _dice.below(2));
                break;
            case 13:
                backend.pressCopy(widget);
                break;
            case 14:
                backend.retryTable(widget);
                break;
            case 15:
                backend.askCellDetail(widget, key(), column);
                break;
            case 16:
            case 17:
                backend.typeInto(widget, text());
                break;
            case 18:
                backend.scrollTable(widget, _dice.below(20), 6);
                break;
            case 19:
                backend.activateRow(widget, key());
                break;
            case 20:
                backend.selectAll(widget);
                break;
            case 21:
                backend.selectCells(widget, _dice.below(4), _dice.below(4), _dice.below(4), _dice.below(4));
                break;
            case 22:
                backend.selectTableRange(widget, _dice.below(8), _dice.below(8));
                break;
            case 23:
                backend.focusOut(widget);
                break;
            case 24:
                backend.clickCell(widget, _dice.below(6), column, _dice.once(3));
                break;
            default:
                edits(widget);
        }
    }

    void chooseSome(int widget, std::optional<std::size_t> column) {
        std::vector<MenuEntry> entries = _harness.backend.menuOf(widget, column);
        std::vector<std::size_t> path;
        while (!entries.empty()) {
            path.push_back(_dice.below(entries.size()));
            std::vector<MenuEntry> next = entries[path.back()].items;
            entries = std::move(next);
        }
        if (!path.empty()) {
            _harness.backend.chooseShownMenu(widget, column, path);
        }
    }

    Dice _dice;
    RandomTable _table{_dice};
    TableHarness _harness;
    RecordingHost _host;
    Interpreter _interpreter{_harness.session, _harness.dispatcher, InterpreterOptions{.host = &_host}};
    std::unique_ptr<Screen> _screen;
};

}  // namespace morph::ui::testing
