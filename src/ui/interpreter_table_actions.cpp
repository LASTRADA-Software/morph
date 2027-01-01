// SPDX-License-Identifier: Apache-2.0

// Tables over an action's rows and over a model.

#include <morph/util/json_write.hpp>

#include "edit_lanes.hpp"
#include "interpreter_grid_detail.hpp"
#include "query_holds.hpp"
#include "shown_failure.hpp"

namespace morph::ui::detail {

namespace {

// Reports the filters a stored state asked for that @p fitted dropped because the table has no such column.
void reportStoredFilters(ScreenCore& core, std::string const& path, table::FitReport const& fitted) {
    for (table::FitDrop const& drop : fitted.dropped) {
        if (drop.what == table::FitDrop::What::Filter || drop.what == table::FitDrop::What::GroupFilter) {
            core.report(path, "the stored filter on `" + drop.id + "` is not applied: the table has no such column");
        }
    }
}

/// What a table over a typed list action is built from: its description, the columns whose kind its first reply
/// decides, the request member its query goes in, the records it watches, and what stops it being paged.
struct ActionTable {
    table::TableDescription description;
    std::vector<std::string> inferKinds;
    std::string queryMember;
    std::vector<std::string> records;
    /// Empty when the table can be paged.
    std::string problem;
    /// Empty when the node's `key`, if any, reads one row field.
    std::string keyProblem;
    /// What the view document's units say that is not taken: a factor of zero or less, or a unit two columns
    /// declare differently.
    std::vector<std::string> unitProblems;
};

/// One `v-columns` entry of a view document, as a table over the action reads it.
struct ViewColumn {
    std::string label;
    std::optional<table::ColumnKind> kind;
    bool hidden = false;
    /// The units the column's quantities are in: its `ExtUnits` and each `x-unitAlternatives` entry.
    std::vector<table::UnitInfo> units;
};

/// The units a `v-columns` entry declares: its `ExtUnits` (`unitAscii` the id, `unitUnicode` the symbol) as the
/// canonical unit, at `x-decimalPlaces`, and each `x-unitAlternatives` entry (`id`, `display`, `decimals`, and
/// `num`/`den`, its factor to the canonical unit, 1 when absent), all in one dimension named by the canonical unit's
/// id. An alternative whose factor is zero or less is left out and said in @p problems.
// NOLINTNEXTLINE(readability-function-cognitive-complexity): reads each `v-columns` entry's canonical unit and its alternatives into one dimension, in the order the schema lists them
std::vector<table::UnitInfo> viewUnitsOf(Json::object_t const& fields, std::vector<std::string>& problems) {
    std::vector<table::UnitInfo> out;
    auto const member = [](Json::object_t const& object, std::string_view name) -> Json const* {
        const auto* const found = object.find(name);
        return found == object.end() ? nullptr : &found->second;
    };
    auto const textOf = [&member](Json::object_t const& object, std::string_view name) -> std::string const* {
        Json const* const value = member(object, name);
        return value == nullptr ? nullptr : std::get_if<std::string>(&value->data);
    };
    auto const integerOf = [&member](Json::object_t const& object,
                                     std::string_view name) -> std::optional<std::int64_t> {
        Json const* const value = member(object, name);
        if (value == nullptr) {
            return std::nullopt;
        }
        if (auto const* const signedValue = std::get_if<std::int64_t>(&value->data)) {
            return *signedValue;
        }
        if (auto const* const unsignedValue = std::get_if<std::uint64_t>(&value->data);
            unsignedValue != nullptr && *unsignedValue <= static_cast<std::uint64_t>(INT64_MAX)) {
            return static_cast<std::int64_t>(*unsignedValue);
        }
        return std::nullopt;
    };
    auto const places = [](std::optional<std::int64_t> value) {
        return static_cast<std::uint32_t>(std::clamp<std::int64_t>(value.value_or(0), 0, math::kMaxDecimalPlaces));
    };
    Json const* const ext = member(fields, "ExtUnits");
    auto const* const extFields = ext != nullptr ? std::get_if<Json::object_t>(&ext->data) : nullptr;
    std::string const* const ascii = extFields != nullptr ? textOf(*extFields, "unitAscii") : nullptr;
    if (ascii == nullptr || ascii->empty()) {
        return out;
    }
    std::string const* const unicode = textOf(*extFields, "unitUnicode");
    out.push_back(table::UnitInfo{.id = *ascii,
                                  .symbol = unicode != nullptr && !unicode->empty() ? *unicode : *ascii,
                                  .dimension = *ascii,
                                  .toBase = math::Rational{1, math::DecimalPlaces{0}},
                                  .decimals = places(integerOf(fields, "x-decimalPlaces"))});
    Json const* const alternatives = member(fields, "x-unitAlternatives");
    auto const* const entries = alternatives != nullptr ? std::get_if<Json::array_t>(&alternatives->data) : nullptr;
    for (Json const& entry : entries != nullptr ? std::span<Json const>{*entries} : std::span<Json const>{}) {
        auto const* const alternative = std::get_if<Json::object_t>(&entry.data);
        std::string const* const columnId = alternative != nullptr ? textOf(*alternative, "id") : nullptr;
        if (columnId == nullptr || columnId->empty() || std::ranges::contains(out, *columnId, &table::UnitInfo::id)) {
            continue;
        }
        auto const num = integerOf(*alternative, "num").value_or(1);
        auto const den = integerOf(*alternative, "den").value_or(1);
        if (num <= 0 || den <= 0) {
            problems.push_back("the unit `" + *columnId + "` has a factor of zero or less; it is not listed");
            continue;
        }
        std::string const* const display = textOf(*alternative, "display");
        out.push_back(table::UnitInfo{.id = *columnId,
                                      .symbol = display != nullptr && !display->empty() ? *display : *columnId,
                                      .dimension = *ascii,
                                      .toBase = math::Rational{math::Numerator{num}, math::Denominator{den},
                                                               math::DecimalPlaces{math::kMaxDecimalPlaces}},
                                      .decimals = places(integerOf(*alternative, "decimals"))});
    }
    return out;
}

/// Lists one column's units beside the units listed already, so the order of the columns does not matter: a column
/// one of whose units is listed joins that unit's dimension, its factors scaled through that unit; any other starts
/// its own. A unit listed already with another dimension or factor is said in @p problems and kept as first listed.
void listViewUnits(std::span<table::UnitInfo const> column, std::vector<table::UnitInfo>& listed,
                   std::vector<std::string>& problems) {
    if (column.empty()) {
        return;
    }
    std::string dimension = column.front().dimension;
    math::Rational scale{1, math::DecimalPlaces{0}};
    for (table::UnitInfo const& unit : column) {
        auto const found = std::ranges::find(listed, unit.id, &table::UnitInfo::id);
        if (found != listed.end()) {
            dimension = found->dimension;
            scale = (found->toBase / unit.toBase).value_or(scale);
            break;
        }
    }
    for (table::UnitInfo unit : column) {
        unit.dimension = dimension;
        unit.toBase = unit.toBase * scale;
        auto const found = std::ranges::find(listed, unit.id, &table::UnitInfo::id);
        if (found == listed.end()) {
            listed.push_back(std::move(unit));
        } else if (found->dimension != unit.dimension || found->toBase != unit.toBase) {
            problems.push_back("the unit `" + unit.id + "` is declared differently by two columns; the first is kept");
        }
    }
}

/// The table a typed list action's node describes. The columns are the node's `columns` parts, else the view
/// document's `v-columns`; the key is the node's `key` when it reads one row field, else the view document's
/// `v-rowKey`, else `id`; a column's kind is the part's literal `kind`, else its `v-columns` entry's, else the first
/// reply's. A catalog carries no reply schema, so nothing else can say what the rows hold.
// NOLINTNEXTLINE(readability-function-cognitive-complexity): the schema, the view document, then the columns.
ActionTable actionTableOf(DocNode const& node, Catalog const& catalog) {
    ActionTable out;
    std::string const action{node.name("action")};
    if (catalog.action) {
        if (std::optional<ActionInfo> const info = catalog.action(action)) {
            for (ActionRecordInfo const& record : info->records) {
                out.records.push_back(record.record);
            }
        }
    }
    if (catalog.schema) {
        if (std::optional<std::string> const schema = catalog.schema(action)) {
            std::vector<std::string> const members = tableQueryMembers(*schema);
            if (members.size() == 1) {
                out.queryMember = members.front();
            }
        }
    }
    if (out.queryMember.empty()) {
        out.problem = "a table over an action needs a query member marked x-table";
        out.queryMember = "query";
    }
    std::vector<std::pair<std::string, ViewColumn>> viewColumns;
    std::string viewKey;
    std::optional<std::string> const view = catalog.view ? catalog.view(action) : std::nullopt;
    if (view) {
        auto const json = parseJson(*view);
        auto const* const object = json ? std::get_if<Json::object_t>(&json->data) : nullptr;
        if (object != nullptr) {
            if (const auto* const key = object->find("v-rowKey"); key != object->end()) {
                if (auto const* const text = std::get_if<std::string>(&key->second.data)) {
                    viewKey = *text;
                }
            }
            const auto* const columns = object->find("v-columns");
            auto const* const entries =
                columns != object->end() ? std::get_if<Json::array_t>(&columns->second.data) : nullptr;
            for (Json const& entry : entries != nullptr ? std::span<Json const>{*entries} : std::span<Json const>{}) {
                auto const* const fields = std::get_if<Json::object_t>(&entry.data);
                auto const text = [fields](std::string_view name) -> std::string const* {
                    const auto* const found = fields->find(name);
                    return found == fields->end() ? nullptr : std::get_if<std::string>(&found->second.data);
                };
                std::string const* const field = fields != nullptr ? text("field") : nullptr;
                if (field == nullptr) {
                    continue;
                }
                ViewColumn column;
                std::string const* const label = text("label");
                column.label = label != nullptr ? *label : *field;
                if (std::string const* const kind = text("kind")) {
                    table::ColumnKind parsed{};
                    if (!glz::read_json(parsed, "\"" + *kind + "\"")) {
                        column.kind = parsed;
                    }
                }
                const auto* const hidden = fields->find("v-hidden");
                column.hidden = hidden != fields->end() && std::get_if<bool>(&hidden->second.data) != nullptr &&
                                *std::get_if<bool>(&hidden->second.data);
                // A column of quantities with units is read as measures, each cell naming its unit.
                column.units = viewUnitsOf(*fields, out.unitProblems);
                if (!column.units.empty() && column.kind == table::ColumnKind::Quantity) {
                    column.kind = table::ColumnKind::Measure;
                }
                viewColumns.emplace_back(*field, std::move(column));
            }
        }
    }
    auto const viewColumn = [&viewColumns](std::string_view columnId) -> ViewColumn const* {
        auto const found =
            std::ranges::find(viewColumns, columnId, [](auto const& entry) -> auto const& { return entry.first; });
        return found == viewColumns.end() ? nullptr : &found->second;
    };
    auto const add = [&out](std::string columnId, std::string label, std::optional<table::ColumnKind> kind, bool shown,
                            ViewColumn const* described) {
        listViewUnits(described != nullptr ? std::span<table::UnitInfo const>{described->units}
                                           : std::span<table::UnitInfo const>{},
                      out.description.units, out.unitProblems);
        if (!kind) {
            out.inferKinds.push_back(columnId);
        }
        out.description.columns.push_back(
            table::TableColumn{.info = table::ColumnInfo{.id = std::move(columnId),
                                                         .kind = kind.value_or(table::ColumnKind::Text),
                                                         .comparator = {},
                                                         .format = {},
                                                         .level = {}},
                               .label = std::move(label),
                               .group = {},
                               .sortable = true,
                               .filterable = true,
                               .shown = shown});
    };
    if (auto const parts = node.partList("columns"); !parts.empty()) {
        for (DocNodePtr const& part : parts) {
            ViewColumn const* const described = viewColumn(part->id);
            std::optional<table::ColumnKind> kind = columnKindNamed(part->name("kind"));
            if (!kind && described != nullptr) {
                kind = described->kind;
            }
            add(part->id, described != nullptr ? described->label : part->id, kind, true, described);
        }
    } else if (view) {
        for (auto const& [columnId, column] : viewColumns) {
            add(columnId, column.label, column.kind, !column.hidden, &column);
        }
    } else if (out.problem.empty()) {
        out.problem = "a table over an action needs its columns, or a view document for the action";
    }
    ExprPtr const key = node.prop("key");
    if (key && key->kind == ExprKind::Row && key->fieldPath.size() == 1) {
        out.description.key = key->fieldPath.front();
    } else {
        out.description.key = viewKey.empty() ? std::string{"id"} : viewKey;
        if (key) {
            out.keyProblem = R"(the key of a table over an action is one row field, {"row": "<id>"}; `)" +
                             out.description.key + "` is used";
        }
    }
    out.description.id = action;
    return out;
}

/// @brief Keeps a model table's selection of the view true to its rows after they changed: a selection of another
///        filter than the rows hold ends, the description's new revision having dropped a filter included, and a
///        key of `except` a reply left out of the view is dropped from it.
/// @param core    The screen.
/// @param element The table's element.
/// @param model   The table.
void fitViewSelection(ScreenCore& core, ElementState& element, ModelTable& model) {
    std::optional<TableSelection> const& current = model.viewSelection.peek();
    if (!current || !current->view) {
        return;
    }
    if (model.window->filter() != current->view->filters) {
        core.runtime().batch([&] {
            model.viewSelection.set(std::nullopt);
            if (element.bound == nullptr) {
                core.session.noteWrite();
                element.selection.set(Value{ValueList{}});
            }
        });
        return;
    }
    TableSelection next = *current;
    auto const dropped =
        std::erase_if(next.except, [&model](table::RowId const& key) { return model.rows->leftView(key); });
    if (dropped > 0) {
        model.viewSelection.set(std::move(next));
    }
}

// A row's key changed: the rows, the drafts and, while an editable table is mounted, its held cells and its focus
// move what they hold by it.
void moveRowKey(ModelTable& model, Key const& from, Key const& target) {
    if (std::shared_ptr<ModelGridSource> const grid = model.editGrid.lock()) {
        grid->moveKey(from, target);
        return;
    }
    model.rows->moveKey(from, target);
    if (model.edits != nullptr) {
        model.edits->moveRow(from, target);
    }
}

/// @brief A reply's moves, which all start from the rows as they were, in an order that makes them one at a time: a
///        move onto a key that itself moves waits until that key has left, and a ring of moves goes over a key of its
///        own.
/// @param moves The moves, each old key once.
/// @return The same moves, one after the other.
std::vector<std::pair<Key, Key>> oneByOne(std::vector<std::pair<Key, Key>> moves) {
    std::vector<std::pair<Key, Key>> ordered;
    while (!moves.empty()) {
        auto const free = std::ranges::find_if(moves, [&moves](auto const& move) {
            return std::ranges::none_of(moves, [&move](auto const& other) { return other.first == move.second; });
        });
        if (free != moves.end()) {
            ordered.push_back(std::move(*free));
            moves.erase(free);
            continue;
        }
        Key const aside{std::string{"\x1Fmoved"}};
        ordered.emplace_back(moves.front().first, aside);
        moves.front().first = aside;
    }
    return ordered;
}

/// @brief Keys after a reply's moves, each once.
/// @param keys  The keys.
/// @param moves The moves.
/// @return The new keys.
std::vector<Key> movedKeys(std::vector<Key> const& keys, std::vector<std::pair<Key, Key>> const& moves) {
    std::vector<Key> out;
    for (Key const& key : keys) {
        auto const found = std::ranges::find(moves, key, &std::pair<Key, Key>::first);
        Key const& now = found == moves.end() ? key : found->second;
        if (!std::ranges::contains(out, now)) {
            out.push_back(now);
        }
    }
    return out;
}

// The selected keys of a table whose selection is keys.
std::vector<Key> selectedKeysOf(ScreenCore& core, ElementState& element) {
    std::vector<Key> out;
    Value const selected = core.runtime().untracked([&] { return tableSelection(element); });
    if (ValueList const* const items = selected.asList()) {
        for (Value const& item : *items) {
            out.push_back(keyOf(item));
        }
    }
    return out;
}

// Rows got new keys: what the table holds by the old ones moves to them, the selection included. A key left out of the
// view's selection leaves its new key out; a selected one selects it.
void moveHeldKeys(ScreenCore& core, ElementState& element, ModelTable& model,
                  std::vector<std::pair<Key, Key>> const& moves) {
    std::optional<TableSelection> view = model.viewSelection.peek();
    std::vector<Key> const keys = view ? std::vector<Key>{} : selectedKeysOf(core, element);
    bool const reselect =
        std::ranges::any_of(moves, [&keys](auto const& move) { return std::ranges::contains(keys, move.first); });
    for (auto const& [from, target] : oneByOne(moves)) {
        moveRowKey(model, from, target);
    }
    if (view) {
        std::vector<Key> const before = view->except;
        view->except = movedKeys(before, moves);
        for (auto const& [from, target] : moves) {
            if (!std::ranges::contains(before, from)) {
                std::erase(view->except, target);
            }
        }
        model.viewSelection.set(std::move(view));
    } else if (reselect && model.config.selectKeys) {
        model.config.selectKeys(movedKeys(keys, moves));
    }
}

// Retains the rows a reply says it changed, all or none: past the bound none is, and the status line says so.
void keepChangedRows(ScreenCore& core, ElementState& element, ModelTable& model, ChangedRowsValue const& changed) {
    std::vector<table::RowId> keys;
    keys.reserve(changed.rows.size());
    for (table::ChangedRow const& row : changed.rows) {
        keys.push_back(row.key);
    }
    if (keys.empty() || model.rows->retain(keys) != RetainResult::OverBound) {
        return;
    }
    table::TableDescription const* const description = model.window->description();
    std::size_t const most = description != nullptr && description->capabilities.maxRetained
                                 ? std::size_t{*description->capabilities.maxRetained}
                                 : table::QueryLimits{}.maxRetained;
    std::string const bound = render::formatCanonicalNumber(std::to_string(most), core.session.formatting().numeric);
    core.tableMessage(element, "The changed rows are not kept in view: a table keeps at most " + bound);
}

/// @brief A model table's ear on the session's runs: the rows a run works on are busy until it settles, the rows its
///        reply could not change are marked failed, a row it gave a new key keeps what this session held by its old
///        one, and a run refused because the rows of its selection of this table's view changed is offered again, on
///        the view as it is now, through the status line.
///
/// Holds the table and its element by reference: the table owns it and removes it before either goes. The screen's
/// scope is held weakly, so the observer keeps nothing of the screen alive.
class TableRuns final : public RunObserver {
public:
    TableRuns(ScreenCore& core, ElementState& element, ModelTable& model)
        : _core{&core}, _element{&element}, _model{&model} {}

    // The rows the run's input names become busy, and their failed marks go. A run of an action that declares an
    // effect on the table's record defers the drop of selected keys that leave the view until it settles, and on a
    // table with `retainChanged` holds the refetches its change events cause.
    void started(RunStarted const& run) override {
        if (_model->rows == nullptr) {
            return;
        }
        _instances.insert_or_assign(run.run, _model->instance.peek());
        markBusy(run);
        auto const& catalog = _core->session.options().catalog;
        std::optional<ActionInfo> const info = catalog.action ? catalog.action(run.action) : std::nullopt;
        if (!info || !info->effects) {
            return;
        }
        std::string const record = recordName();
        if (std::ranges::none_of(*info->effects, [&record](ActionEffect const& effect) {
                return effect.record && *effect.record == record;
            })) {
            return;
        }
        _changing.insert(run.run);
        if (_model->retainChanged) {
            _held.insert(run.run);
            _model->rows->holdRefetches(run.run);
        }
    }

    // Edits that wait behind a row's earlier one, and drafts, are the last person's.
    void cleared() override {
        if (std::shared_ptr<ModelGridSource> const grid = _model->editGrid.lock()) {
            grid->forgetRows();
        } else if (_model->edits != nullptr) {
            _model->edits->forgetRows();
        }
    }

    // A selected key that left the view is dropped from the selection and its failed mark goes; while a run that
    // changes the table is in flight the drop waits for it to settle, since its reply may name the key as a row's
    // old key, and its own change event can come before it.
    void rowsChanged() {
        if (_model->rows == nullptr || _model->viewSelection.peek()) {
            return;
        }
        std::vector<Key> left;
        for (Key const& key : selectedKeys()) {
            if (_model->rows->leftView(key)) {
                left.push_back(key);
            }
        }
        if (left.empty()) {
            return;
        }
        if (!_changing.empty()) {
            _deferred.insert(left.begin(), left.end());
            return;
        }
        drop(left);
    }

    // NOLINTNEXTLINE(readability-function-cognitive-complexity): handles a settled run: its refusal, field errors, failed rows and replies in the order the run reports them
    void settled(RunSettled const& run) override {
        bool const held = _held.erase(run.run) > 0;
        // A run started while the table read another instance names that one's rows by its keys.
        auto const started = _instances.extract(run.run);
        bool const ours = started.empty() || started.mapped() == _model->instance.peek();
        if (_model->rows != nullptr) {
            _model->rows->states().settle(run.run);
            std::vector<Key> moved;
            if (run.succeeded && ours) {
                applyReply(run, moved);
            }
            if (held && ours) {
                keepChanged(run);
            }
            if (_changing.erase(run.run) > 0 && _changing.empty()) {
                std::vector<Key> left;
                for (Key const& key : std::exchange(_deferred, {})) {
                    if (_model->rows->leftView(key) && !std::ranges::contains(moved, key)) {
                        left.push_back(key);
                    }
                }
                drop(left);
            }
            _model->marksRevision.set(_model->marksRevision.peek() + 1);
            if (held) {
                _model->rows->releaseRefetches(run.run);
            }
        }
        // The rows of another instance are not those the user selected, so nothing is offered over them.
        if (run.refusalCode != "morph.table.viewChanged" || _model->rows == nullptr || !ours) {
            return;
        }
        auto const& catalog = _core->session.options().catalog;
        std::optional<std::string> const schema = catalog.schema ? catalog.schema(run.action) : std::nullopt;
        ValueRecord const* const body = run.body.asRecord();
        if (!schema || body == nullptr) {
            return;
        }
        std::string const record = _model->modelType + "." + _model->id;
        for (TableInput const& input : tableInputsOf(*schema)) {
            if (input.kind != TableInputKind::Selection || input.record != record) {
                continue;
            }
            auto const member = body->find(input.member);
            Value const* const view = member == body->end() ? nullptr : member->second.field("view");
            if (view == nullptr || view->isNull()) {
                continue;
            }
            // Offered only by a table whose view is the one refused: another table of the record, or this one
            // under another filter now, would run the action over rows the user did not select for it.
            table::FilterSpec refused;
            Value const* const filters = view->field("filters");
            if (filters == nullptr || glz::read_json(refused, canonicalJson(*filters)) ||
                refused != _model->window->filter()) {
                continue;
            }
            auto taken = _model->rows->selectView();
            if (!taken) {
                continue;
            }
            // The mutation went with what declared it: there is nothing to run again.
            if (!run.rerun) {
                return;
            }
            TableSelection again{.keys = {}, .view = std::move(*taken), .except = {}};
            if (Value const* const except = member->second.field("except"); except != nullptr) {
                if (ValueList const* const keys = except->asList()) {
                    for (Value const& key : *keys) {
                        again.except.push_back(keyOf(key));
                    }
                }
            }
            auto const json = parseJson(selectionJsonOf(again));
            auto selection = json ? valueFromJson(*json) : std::expected<Value, std::string>{Value{}};
            if (!selection) {
                return;
            }
            ValueRecord nextBody = *body;
            nextBody.insert_or_assign(input.member, std::move(*selection));
            SelectedCount const counted = _model->rows->selectedCount(again);
            std::int64_t const rows = counted.rows;
            bool const about = counted.kind == CountKind::Approximate;
            bool const more = about && _model->rows->counts().view.kind == table::TotalKind::AtLeast;
            std::string const runId = "rerun." + std::to_string(run.run);
            auto const rerun = [model = _model, again, rerun = run.rerun, nextBody = Value{std::move(nextBody)},
                                instance = _model->instance.peek()] {
                if (model->instance.peek() != instance) {
                    return;
                }
                model->viewSelection.set(again);
                rerun(nextBody);
            };
            _core->tableMessage(
                *_element,
                "The rows changed since you selected them: " + std::string{about ? "about " : ""} +
                    render::formatCanonicalNumber(std::to_string(rows), _core->session.formatting().numeric) +
                    (more ? " or more" : "") +
                    (rows == 1 && !more ? " row now. Run on these?" : " rows now. Run on these?"),
                {{StatusEntry{.id = runId, .label = "Run on these"}, rerun}});
            return;
        }
    }

private:
    // Retains the rows the run's reply says it changed.
    void keepChanged(RunSettled const& run) {
        if (!run.succeeded) {
            return;
        }
        auto const& catalog = _core->session.options().catalog;
        std::optional<ActionInfo> const info = catalog.action ? catalog.action(run.action) : std::nullopt;
        if (!info) {
            return;
        }
        keepChangedRows(*_core, *_element, *_model, changedRowsOf(run.reply, *info, recordName()));
    }

    [[nodiscard]] std::string recordName() const { return _model->modelType + "." + _model->id; }

    // The selected keys, while the selection is keys.
    [[nodiscard]] std::vector<Key> selectedKeys() const { return selectedKeysOf(*_core, *_element); }

    // Selects @p keys as the user's selection does.
    void select(std::vector<Key> const& keys) {
        if (_model->config.selectKeys) {
            _model->config.selectKeys(keys);
        }
    }

    // Drops keys that left the view from the selection and from the failed marks.
    void drop(std::vector<Key> const& left) {
        if (left.empty()) {
            return;
        }
        _model->rows->states().clearFailed(left);
        std::vector<Key> kept = selectedKeys();
        if (std::erase_if(kept, [&left](Key const& key) { return std::ranges::contains(left, key); }) > 0) {
            select(kept);
        }
        _model->marksRevision.set(_model->marksRevision.peek() + 1);
    }

    // The keys a member of a run's input names, as a key list or a row's key.
    [[nodiscard]] static std::vector<Key> keysIn(Value const* list) {
        std::vector<Key> out;
        if (ValueList const* const items = list == nullptr ? nullptr : list->asList()) {
            for (Value const& item : *items) {
                out.push_back(keyOf(item));
            }
        }
        return out;
    }

    // The rows a run's input names for this table become busy for it: a `RowSelection` member's keys, or every row
    // of its view but `except`, and a `RowRef` member's row. Their failed marks go.
    void markBusy(RunStarted const& run) {
        auto const& catalog = _core->session.options().catalog;
        std::optional<std::string> const schema = catalog.schema ? catalog.schema(run.action) : std::nullopt;
        ValueRecord const* const body = run.body.asRecord();
        if (!schema || body == nullptr) {
            return;
        }
        std::string const record = recordName();
        RowStates& states = _model->rows->states();
        bool marked = false;
        for (TableInput const& input : tableInputsOf(*schema)) {
            auto const member = body->find(input.member);
            if (input.record != record || member == body->end() || member->second.isNull()) {
                continue;
            }
            Value const& named = member->second;
            if (input.kind == TableInputKind::Row || input.kind == TableInputKind::CellEdit) {
                std::vector<Key> const one{keyOf(named)};
                states.clearFailed(one);
                states.busyKeys(run.run, one);
            } else if (Value const* const view = named.field("view"); view != nullptr && !view->isNull()) {
                std::vector<Key> except = keysIn(named.field("except"));
                std::int64_t const count =
                    _model->rows->selectedCount(TableSelection{.keys = {}, .view = ViewSelection{}, .except = except})
                        .rows;
                std::vector<Key> marks = states.failedKeys();
                std::erase_if(marks, [&except](Key const& key) { return std::ranges::contains(except, key); });
                states.clearFailed(marks);
                states.busyView(run.run, std::move(except), count);
            } else {
                std::vector<Key> keys = keysIn(named.field("keys"));
                states.clearFailed(keys);
                states.busyKeys(run.run, std::move(keys));
            }
            marked = true;
        }
        if (marked) {
            _model->marksRevision.set(_model->marksRevision.peek() + 1);
        }
    }

    // Whether this session holds anything by a key: the selection, the focus, a retained row, a busy or failed state,
    // or a drop waiting for the runs to settle.
    [[nodiscard]] bool holds(Key const& key) const {
        RowStates const& states = _model->rows->states();
        std::optional<TableSelection> const& view = _model->viewSelection.peek();
        bool const selected =
            view ? std::ranges::contains(view->except, key) : std::ranges::contains(selectedKeys(), key);
        return selected || (_model->config.focused && _model->config.focused->key == key) ||
               std::ranges::contains(_model->window->retained(), key) || states.isBusy(key) ||
               states.failure(key).has_value() || _deferred.contains(key) ||
               (_model->edits != nullptr && _model->edits->rowEdited(key));
    }

    // A reply's failed rows are marked, and each changed row with a `from` this session holds moves what it holds
    // from that key to the new one: the selection, the retained rows and the states. Every `from` goes to the mount,
    // which moves its focus and highlight by its own keys: focus the action's own event already moved off the old row
    // is held only there. @p moved gets each old key moved here.
    // NOLINTNEXTLINE(readability-function-cognitive-complexity): applies a reply: failed rows are marked, then each changed row with a `from` moves what the session holds; the second step reads the first's marks
    void applyReply(RunSettled const& run, std::vector<Key>& moved) {
        auto const& catalog = _core->session.options().catalog;
        std::optional<ActionInfo> const info = catalog.action ? catalog.action(run.action) : std::nullopt;
        if (!info) {
            return;
        }
        ChangedRowsValue const changed = changedRowsOf(run.reply, *info, recordName());
        _model->rows->states().fail(changed.failed);
        std::vector<std::pair<Key, Key>> moves;
        std::vector<std::pair<Key, Key>> told;
        for (table::ChangedRow const& row : changed.rows) {
            if (!row.from || *row.from == row.key) {
                continue;
            }
            told.emplace_back(*row.from, row.key);
            if (holds(*row.from)) {
                moves.emplace_back(*row.from, row.key);
            }
        }
        // The mount is told after the selection is rewritten: a handler reading both in one turn sees them agree.
        auto const tell = [this, &told] {
            if (!told.empty()) {
                _model->keyMoves.set(
                    KeyMoves{.generation = _model->keyMoves.peek().generation + 1, .moves = std::move(told)});
            }
        };
        if (moves.empty()) {
            tell();
            return;
        }
        for (auto const& [from, target] : moves) {
            moved.push_back(from);
            _deferred.erase(from);
        }
        moveHeldKeys(*_core, *_element, *_model, moves);
        tell();
    }

    ScreenCore* _core;
    ElementState* _element;
    ModelTable* _model;
    // The runs in flight, each with the instance the table read when it started.
    std::map<std::uint64_t, std::uint64_t> _instances;
    // The runs holding the rows' refetches.
    std::set<std::uint64_t> _held;
    // The runs in flight of actions that change the table's record, and the selected keys that left the view while
    // one was: dropped when the last settles, unless a reply named them as a row's old key.
    std::set<std::uint64_t> _changing;
    std::set<Key> _deferred;
};

// The field errors a reply names in its reserved `errors` member: the first message of each entry, by the name the
// action's input gives the field, `value`, or a member of `values` without its prefix.
std::vector<table::FieldError> editErrorsOf(Value const& reply, FormatContext const& format) {
    std::vector<table::FieldError> out;
    ValueRecord const* const errors = reply.field("errors") != nullptr ? reply.field("errors")->asRecord() : nullptr;
    if (errors == nullptr) {
        return out;
    }
    for (auto const& [path, entry] : *errors) {
        std::string message;
        if (std::string const* const text = entry.asString()) {
            message = *text;
        } else if (ValueList const* const list = entry.asList();
                   list != nullptr && !list->empty() && list->front().asString() != nullptr) {
            message = *list->front().asString();
        }
        // A refusal without words is one all the same; an empty list names no error.
        if (ValueList const* const list = entry.asList(); entry.isNull() || (list != nullptr && list->empty())) {
            continue;
        }
        if (message.empty()) {
            message = shownInternalFailure("a field error of `" + path + "` with no message", format);
        }
        constexpr std::string_view kValues = "values.";
        std::string name = path.starts_with(kValues) ? path.substr(kValues.size()) : path;
        out.push_back(table::FieldError{.column = std::move(name), .message = std::move(message)});
    }
    return out;
}

// One call of a row commit: a `CellEdit` of one cell, or a `RowEdit` of the cells its action edits.
struct RowEditCall {
    std::string action;
    std::string rest;                  // the body after its key
    std::vector<std::string> names;    // what a field error calls each cell
    std::vector<std::string> columns;  // the column of each of `names`
};

struct RowEditCalls {
    std::vector<RowEditCall> calls;
    std::vector<table::FieldError> refused;  // the cells no call carries
};

// The calls a row commit is sent as, under the description held now.
RowEditCalls rowEditCalls(table::TableDescription const* description, table::RowEditRequest const& request) {
    RowEditCalls out;
    std::map<std::string, RowEditCall, std::less<>> rowEdits;
    for (table::EditCell const& cell : request.cells) {
        table::EditInfo const* edit = nullptr;
        if (description != nullptr) {
            auto const found = std::ranges::find_if(
                description->columns, [&](table::TableColumn const& column) { return column.info.id == cell.column; });
            edit = found != description->columns.end() && found->edit ? &*found->edit : nullptr;
        }
        std::string const& name = cell.member.empty() ? cell.column : cell.member;
        if (edit == nullptr) {
            out.refused.push_back(
                table::FieldError{.column = name, .message = "This column is not edited here any more"});
        } else if (edit->member.empty()) {
            out.calls.push_back(RowEditCall{.action = edit->action,
                                            .rest = R"(,"value":)" + cell.json + "}",
                                            .names = {name},
                                            .columns = {cell.column}});
        } else {
            RowEditCall& call = rowEdits[edit->action];
            call.names.push_back(name);
            call.columns.push_back(cell.column);
            call.rest +=
                (call.rest.empty() ? "" : ",") + ::morph::json::write(edit->member).value_or("\"\"") + ":" + cell.json;
        }
    }
    for (auto& [action, call] : rowEdits) {
        call.action = action;
        call.rest = R"(,"values":{)" + call.rest + "}}";
        out.calls.push_back(std::move(call));
    }
    return out;
}

std::string rowKeyJson(table::RowId const& row) {
    return std::visit(
        [](auto const& value) -> std::string {
            if constexpr (std::is_same_v<std::decay_t<decltype(value)>, std::string>) {
                return ::morph::json::write(value).value_or("\"\"");
            } else {
                return std::to_string(value);
            }
        },
        row);
}

// The table that made a row commit, while its screen is open and it reads the instance the commit went to. Nothing of
// it is touched otherwise.
struct EditMaker {
    ScreenCore* core = nullptr;
    ModelTable* model = nullptr;
    async::CallbackToken alive;
    std::uint64_t instance = 0;
    table::RowEditDone done;

    [[nodiscard]] bool open() const { return alive.active(); }
    [[nodiscard]] bool here() const { return open() && model->instance.peek() == instance; }
};

// A row commit whose calls are out. It settles once every call has: refused with each call's field errors, a failed
// row or a failure's sentence, else succeeded. A changed row with a `from` moves what the table holds by key. A
// success whose replies name the row as changed waits for the change event's refetch; one that names it nowhere
// changed nothing the window would fetch, so the row counts as fetched at once.
class RowEditRun : public std::enable_shared_from_this<RowEditRun> {
public:
    RowEditRun(Session& session, EditTarget target, std::string modelType, std::string table, RowEditCalls calls,
               EditMaker maker, table::RowId const& row, std::shared_ptr<QueryHold> hold, EditLanes::Settled settled)
        : _session{&session},
          _lanes{session.editLanes()},
          _target{std::move(target)},
          _modelType{std::move(modelType)},
          _table{std::move(table)},
          _calls{std::move(calls.calls)},
          _errors{std::move(calls.refused)},
          _maker{std::move(maker)},
          _sentRow{row},
          _row{row},
          _hold{std::move(hold)},
          _settled{std::move(settled)} {}

    void send() {
        // What waited since before another person signed in is not sent under that person's name.
        if (_target.clearings != _session->clearings()) {
            _calls.clear();
            if (_errors.empty()) {
                _errors.push_back(
                    table::FieldError{.column = {}, .message = "Another person signed in before this was saved"});
            }
            settle();
            return;
        }
        // As a run on a table with `retainChanged` does: the row an edit moves out of the filter is retained before
        // the refetch its change event asks for. The session counts its runs from 1 up, so these count from the other
        // end.
        if (_maker.here() && _maker.model->retainChanged) {
            _held = ~_maker.model->editsSent++;
            _maker.model->rows->holdRefetches(_held);
        }
        _remaining = _calls.size();
        std::string const head = R"({"key":)" + rowKeyJson(_sentRow);
        // By index and size taken first: a call that settles at once does not end the loop early.
        for (std::size_t at = 0, count = _calls.size(); at < count; ++at) {
            if (_target.channel == nullptr) {
                failed(at, std::make_exception_ptr(std::runtime_error{"the node's model alias is not bound"}));
                continue;
            }
            try {
                _target.channel->execute(_calls.at(at).action, head + _calls.at(at).rest, CallOptions{})
                    .then([self = shared_from_this(), at](std::string const& text) {
                        if (!self->_lanes.expired()) {
                            self->replied(at, text);
                        }
                    })
                    .onError([self = shared_from_this(), at](std::exception_ptr const& error) {
                        if (!self->_lanes.expired()) {
                            self->failed(at, error);
                        }
                    });
            } catch (...) {
                failed(at, std::current_exception());
            }
        }
    }

private:
    // A refusal is this call's cells': a request of several calls settles as one, and another call's cells may
    // have been saved, so a refusal that names none of this call's cells (a field error of another name, a failed
    // row, a failure's sentence) is put on each of them by name rather than reaching every cell of the row.
    // An error naming one of this call's cells is put on that cell by its column, since two calls' cells may
    // answer to one name (`value`).
    void refuse(std::size_t index, table::FieldError error) {
        if (_calls.size() == 1) {
            _errors.push_back(std::move(error));
            return;
        }
        RowEditCall const& call = _calls.at(index);
        for (std::size_t cell = 0; cell < call.names.size(); ++cell) {
            if (call.names.at(cell) == error.column) {
                _errors.push_back(
                    table::FieldError{.column = call.columns.at(cell), .message = std::move(error.message)});
                return;
            }
        }
        for (std::string const& column : call.columns) {
            _errors.push_back(table::FieldError{.column = column, .message = error.message});
        }
    }

    void replied(std::size_t index, std::string const& text) {
        RowEditCall const& call = _calls.at(index);
        auto const json = parseJson(text);
        Value const reply = json ? valueFromJson(*json).value_or(Value{}) : Value{};
        std::vector<table::FieldError> errors = editErrorsOf(reply, _session->formatting());
        if (!errors.empty()) {
            for (table::FieldError& error : errors) {
                refuse(index, std::move(error));
            }
            finishOne();
            return;
        }
        Catalog const& catalog = _session->options().catalog;
        std::optional<ActionInfo> const info = catalog.action ? catalog.action(call.action) : std::nullopt;
        if (!info || !applyChanged(index, changedRowsOf(reply, *info, _modelType + "." + _table))) {
            std::ranges::copy(call.columns, std::back_inserter(_saved));
        }
        // The edit's effects reach the cache and the watched records, as a form's do, though its screen closed.
        _session->actionSucceeded(_modelType, call.action, reply, ReplyUse::Applied, _target.token);
        finishOne();
    }

    // What the reply says of the rows it changed. True when it names this row as failed.
    bool applyChanged(std::size_t index, ChangedRowsValue const& changed) {
        bool failed = false;
        std::vector<table::FailedRow> others;
        for (table::FailedRow const& other : changed.failed) {
            // The key the call named, too: the row's other call may have given it a new one since.
            if (other.key == _row || other.key == _sentRow) {
                failed = true;
                refuse(index, table::FieldError{.column = {}, .message = other.message});
            } else {
                others.push_back(other);
            }
        }
        std::vector<std::pair<Key, Key>> moves;
        for (table::ChangedRow const& row : changed.rows) {
            bool const moved = row.from && *row.from == _row && row.key != _row;
            _named = _named || row.key == _row || row.key == _sentRow || moved;
            if (moved) {
                moves.emplace_back(*row.from, row.key);
            }
        }
        if (!moves.empty()) {
            _row = moves.back().second;
        }
        if (!_maker.here()) {
            // The reply's keys are of an instance no table of this commit shows.
            return failed;
        }
        ScreenCore& core = *_maker.core;
        ModelTable& model = *_maker.model;
        if (!others.empty()) {
            model.rows->states().fail(others);
            model.marksRevision.set(model.marksRevision.peek() + 1);
        }
        if (!moves.empty()) {
            moveHeldKeys(core, *model.config.element, model, moves);
            model.keyMoves.set(
                KeyMoves{.generation = model.keyMoves.peek().generation + 1, .moves = std::move(moves)});
        }
        if (model.retainChanged) {
            keepChangedRows(core, *model.config.element, model, changed);
        }
        return failed;
    }

    void failed(std::size_t index, std::exception_ptr const& error) {
        refuse(index, table::FieldError{.column = {}, .message = shownFailureText(error, _session->formatting())});
        // The permissions the client holds are behind the server's.
        if (_maker.open() && _session->classify(error) == "denied" && _maker.core->host != nullptr) {
            _maker.core->host->permissionsStale();
        }
        finishOne();
    }

    void finishOne() {
        if (--_remaining == 0) {
            settle();
        }
    }

    void settle() {
        // Kept: the lane's next edit, or the table's, may destroy what holds this run.
        std::shared_ptr<RowEditRun> const self = shared_from_this();
        if (_held != 0 && _maker.open()) {
            _maker.model->rows->releaseRefetches(_held);
        }
        if (_maker.here()) {
            tellTable();
        } else if (!_errors.empty()) {
            ::morph::log::logWarn("an edit of `{}.{}` was not saved after its table was left: {}", _modelType, _table,
                                  _errors.front().message);
        }
        if (!_lanes.expired()) {
            _settled(_row);
        }
        // Last: the table and the lane have sent the row's next edit by now, which holds in its turn.
        endHold(_hold);
    }

    void tellTable() {
        ModelTable& model = *_maker.model;
        table::RowEditDone const done = std::move(_maker.done);
        if (!_errors.empty()) {
            if (model.edits != nullptr) {
                model.edits->columnsSaved(_row, _saved);
            }
            done(std::unexpected(std::move(_errors)));
            return;
        }
        done({});
        // The table may have gone in the handler of the edit's settling.
        if (!_named && _maker.here() && model.edits != nullptr) {
            model.edits->rowFetched(_row);
            if (std::shared_ptr<ModelGridSource> const grid = model.editGrid.lock()) {
                grid->touch();
            }
        }
    }

    Session* _session;
    std::weak_ptr<EditLanes> _lanes;
    EditTarget _target;
    std::string _modelType;
    std::string _table;
    std::vector<RowEditCall> _calls;
    std::vector<table::FieldError> _errors;
    EditMaker _maker;
    table::RowId _sentRow;
    table::RowId _row;
    std::shared_ptr<QueryHold> _hold;  // the cache's reads of the instance, until every call settled
    EditLanes::Settled _settled;
    std::size_t _remaining = 0;
    std::vector<std::string> _saved;  // the columns whose call was not refused
    bool _named = false;
    std::uint64_t _held = 0;  // what holds the refetches until every call settled; 0 for nothing
};

// Puts a row commit in its row's lane. It holds the instance's reads back from now on, also while it waits there.
void addRowEdit(ScreenCore const& core, ModelTable const& model, table::RowId const& row, RowEditCalls calls,
                EditTarget const& target, EditMaker maker) {
    std::shared_ptr<QueryHold> hold;
    for (RowEditCall const& call : calls.calls) {
        if (hold == nullptr) {
            hold = core.session.holdQueries(model.modelType, target.token, call.action);
        }
    }
    core.session.editLanes()->add(
        EditLanes::Lane{model.modelType + "." + model.id, target.token, row},
        [&session = core.session, target, modelType = model.modelType, table = model.id, calls = std::move(calls),
         maker = std::move(maker), hold = std::move(hold)](table::RowId const& now, EditLanes::Settled settled) {
            std::make_shared<RowEditRun>(session, target, modelType, table, calls, maker, now, hold,
                                         std::move(settled))
                ->send();
        });
}

// Sends a row commit of a model's table to the instance its alias names now, not as a run of the session, so no row is
// busy for it: a call per `CellEdit` cell, and one per `RowEdit` action with every cell of the request it edits.
void sendRowEdit(ScreenCore& core, ModelTable& model, table::RowEditRequest const& request, table::RowEditDone done) {
    RowEditCalls calls = rowEditCalls(model.window->description(), request);
    if (calls.calls.empty()) {
        done(calls.refused.empty() ? std::expected<void, std::vector<table::FieldError>>{}
                                   : std::unexpected(std::move(calls.refused)));
        return;
    }
    model.editTarget = EditTarget{.channel = channelOf(*model.alias, core),
                                  .token = core.runtime().untracked([&] { return model.alias->token->get(); }),
                                  .clearings = core.session.clearings()};
    addRowEdit(core, model, request.row, std::move(calls), model.editTarget,
               EditMaker{.core = &core,
                         .model = &model,
                         .alive = model.scope.token(),
                         .instance = model.instance.peek(),
                         .done = std::move(done)});
}

}  // namespace

void sendLeftEdits(ScreenCore const& core, ModelTable& model, std::vector<table::RowEditRequest> const& requests) {
    for (table::RowEditRequest const& request : requests) {
        RowEditCalls calls = rowEditCalls(model.window->description(), request);
        if (calls.calls.empty()) {
            continue;
        }
        // An edit waits only behind one that went to the same instance.
        addRowEdit(core, model, request.row, std::move(calls), model.editTarget, EditMaker{});
    }
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): wires a model's table: rows, runs, states, selection and actions, each taking the config and element the previous stage set up
void ScreenCore::wireModelTable(ElementState& element) {
    DocNode const& node = *element.node;
    RtScope& scope = *element.scope;
    auto made = std::make_unique<ModelTable>(runtime());
    ModelTable& model = *made;
    element.modelTable = std::move(made);
    model.core = this;
    model.element = &element;
    modelTables.push_back(&element);
    NameRef const* const named = scope.find(node.name("model"));
    ModelAlias* const alias = named != nullptr && named->category == NameCategory::Model ? named->model : nullptr;
    if (alias == nullptr) {
        report(node.path, "the table's `model` names no model alias of this scope");
        return;
    }
    std::string const action{node.name("action")};
    model.id = action.empty() ? std::string{node.name("table")} : action;
    model.modelType = alias->decl->type;
    model.statusShown = node.flag("status", true);
    model.retainChanged = node.flag("retainChanged");
    TableConfig& config = model.config;
    config.element = &element;
    auto const [allowed, menus] = configurableOf(node);
    config.allowed = allowed;
    config.menus = menus;
    // The bound the server's `limits` set, which the description carries.
    config.maxSortKeys = [&model] {
        table::TableDescription const* const description = model.window->description();
        return description == nullptr ? std::size_t{8} : std::size_t{description->capabilities.maxSortKeys};
    };
    config.message = [this, &element](std::string text) { tableMessage(element, std::move(text)); };
    config.touch = [this, &element] { tableGesture(element); };
    config.save = [&model](table::StateDocument const& document, StateParts parts) {
        if (model.stateKey) {
            table::StateDocument withCarried = document;
            withCarried.carried = model.config.carried;
            model.states->changed(*model.stateKey, withCarried, parts);
        }
    };
    // The filters the rows hold; the user's go to the rows through `ObservedRows`, which marks them the user's.
    config.filters = [&model] {
        static_cast<void>(model.version.get());
        return model.filter;
    };
    config.setFilters = [this, &model, &element](table::FilterSpec const& filter) {
        if (auto const set = model.rows->setFilter(filter); !set) {
            tableMessage(element, "The filter is refused: " + set.error().message);
            return false;
        }
        model.filter = filter;
        model.heldFilter.reset();
        model.bump();
        return true;
    };
    config.rows = [&model]() -> TableRows* { return model.rows.get(); };
    config.declaredGroups = [&model] {
        table::TableDescription const* const description = model.window->description();
        return description == nullptr ? std::vector<table::ColumnGroupInfo>{} : description->groups;
    };
    config.description = [&model]() -> std::optional<table::TableDescription> {
        table::TableDescription const* const description = model.window->description();
        return description == nullptr ? std::nullopt : std::optional<table::TableDescription>{*description};
    };
    // A bound layout is controlled, as a bound sort is: any expression but a literal `null` binds it.
    if (ExprPtr const layout = node.prop("layout");
        layout && (layout->kind != ExprKind::Literal || !layout->literal.isNull())) {
        config.bound = &scope.nodes.computed([&scope, layout] { return evalIn(scope, nullptr, layout); });
    }
    std::string qualifier = _doc->id;
    bool persists = true;
    if (ExprPtr const persist = node.prop("persist"); persist && persist->kind == ExprKind::Literal) {
        if (bool const* const flag = persist->literal.asBool()) {
            persists = *flag;
        } else if (std::string const* const name = persist->literal.asString()) {
            qualifier = *name;
        }
    }
    model.states = session.tableStates();
    if (persists && model.states != nullptr) {
        model.stateKey = table::TableStateKey{.application = session.options().application,
                                              .model = model.modelType,
                                              .table = model.id,
                                              .qualifier = std::move(qualifier),
                                              .part = "state"};
    }
    // A model's table is described by its `describe` action; a typed list action by the client, from the node's
    // columns or the action's view document.
    std::optional<ActionTable> typed;
    if (action.empty()) {
        model.describeDecl = QueryDecl{.name = {},
                                       .path = node.path,
                                       .model = std::string{node.name("model")},
                                       .action = "Table." + model.id + ".describe",
                                       .evaluate = false,
                                       .body = nullptr,
                                       .when = nullptr,
                                       .debounce = 0,
                                       .refreshEvery = 0,
                                       .staleTime = 0};
        model.describe = std::make_unique<QueryRuntime>(model.describeDecl, scope, alias);
    } else {
        typed = actionTableOf(node, session.options().catalog);
        if (!typed->problem.empty()) {
            report(node.path, typed->problem);
        }
        if (!typed->keyProblem.empty()) {
            report(pointerAppend(node.path, "key"), typed->keyProblem);
        }
        for (std::string const& problem : typed->unitProblems) {
            report(node.path, problem);
        }
    }
    Value const body =
        node.prop("body") ? runtime().untracked([&] { return evalIn(scope, nullptr, node.prop("body")); }) : Value{};
    // The table owns these members of the query; a body that gives one has it replaced, which is said, since the
    // body is the query's fixed part and the author may have meant it to restrict the rows.
    if (ValueRecord const* const fixed = body.asRecord()) {
        if (auto const query = fixed->find("query"); query != fixed->end() && query->second.asRecord() != nullptr) {
            for (std::string_view const owned : {"sort", "filters", "page", "columns", "keys", "retry"}) {
                if (query->second.asRecord()->contains(owned)) {
                    report(pointerAppend(pointerAppend(pointerAppend(node.path, "body"), "query"), owned),
                           "`" + std::string{owned} + "` is the table's own; the body's is not used");
                }
            }
        }
    }
    model.waiting = model.stateKey.has_value();
    model.window = std::make_shared<WindowRows>(
        session, WindowRowsOptions{
                     .channel = channelOf(*alias, *this),
                     .table = typed ? std::string{} : model.id,
                     .action = action,
                     .queryMember = typed ? typed->queryMember : std::string{},
                     .inferKinds = typed ? typed->inferKinds : std::vector<std::string>{},
                     .records = typed ? typed->records : std::vector<std::string>{model.modelType + "." + model.id},
                     .body = body,
                     .pageSize = 200,
                     .maxPages = 8,
                     .maxKeys = 1000,
                     .maxColumns = 96,
                     .restoring = model.waiting});
    element.tableWindow = model.window;
    model.rows = std::make_shared<ObservedRows>(
        model.window, model.scope.token().guard([this, &model, &element] {
            model.bump();
            model.marksRevision.set(model.marksRevision.peek() + 1);
            fitViewSelection(*this, element, model);
            if (model.locateFailed && !model.window->error()) {
                model.locateFailed = false;
                model.relocate.set(model.relocate.peek() + 1);
            }
            if (model.runs != nullptr) {
                // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast): `model.runs` is created as a `TableRuns` by this table's own wiring, so the downcast cannot fail
                static_cast<TableRuns&>(*model.runs).rowsChanged();
            }
        }),
        model.scope.token().guard([this, &element] { tableGesture(element); }),
        model.scope.token().guard([&model] { model.resets.set(model.resets.peek() + 1); }),
        model.scope.token().guard([this, &model, &element] {
            model.userFiltered = true;
            tableGesture(element);
        }));
    element.tableRows = model.rows;
    model.calls = aliasCalls(alias);
    model.alias = alias;
    model.edits = std::make_unique<table::CellEdits>(
        [this, &model](table::RowEditRequest const& request, table::RowEditDone done) {
            sendRowEdit(*this, model, request, std::move(done));
        });
    // A keyed refetch that found no row for a key: the row was deleted or left the filter, and its drafts go.
    model.window->onRowsAbsent(model.scope.token().guard([&model](std::span<table::RowId const> keys) {
        if (std::shared_ptr<ModelGridSource> const grid = model.editGrid.lock()) {
            grid->rowsAbsent(keys);
            if (model.gridGone) {
                model.gridGone(keys);
            }
            return;
        }
        for (table::RowId const& key : keys) {
            model.edits->rowAbsent(key);
        }
    }));
    model.token = runtime().untracked([&] { return alias->token->get(); });
    scope.nodes.effect([this, &model, &element, alias] {
        std::string const token = alias->token->get();
        runtime().untracked([&] {
            if (token != model.token) {
                model.token = token;
                anotherInstance(element, channelOf(*alias, *this));
            }
        });
    });
    model.runs = std::make_unique<TableRuns>(*this, element, model);
    session.addRunObserver(model.runs.get());
    if (model.describe != nullptr) {
        model.window->onStaleDescription(model.scope.token().guard([&model] { model.describe->invalidate(); }));
    }
    // Heard while the first reply is read: the filter held meanwhile goes once that reply is taken.
    model.window->onInferred(model.scope.token().guard([this, &model, &element] {
        runtime().owner().post(model.scope.token().guard([this, &element] { inferredTable(element); }));
    }));
    // Called inside a binding, where no signal may be written: the misses of one turn are fetched by one task.
    model.onMissing = [this, &model](std::string_view field) {
        bool const first = model.missing.empty();
        model.missing.emplace(field);
        if (!first) {
            return;
        }
        // A field no column of the description has is dropped by the rows, which never name it to the server.
        runtime().owner().post(model.scope.token().guard([&model] {
            std::set<std::string, std::less<>> const missed = std::exchange(model.missing, {});
            model.rows->fetchAlso(std::vector<std::string>{missed.begin(), missed.end()});
        }));
    };
    // A literal sort is the default a stored one replaces; any other expression binds it.
    // NOLINTNEXTLINE(readability-simplify-boolean-expr): the literal-null test is kept as written so the comment above it reads as the condition
    if (ExprPtr const sort = node.prop("sort"); sort && !(sort->kind == ExprKind::Literal && sort->literal.isNull())) {
        if (sort->kind == ExprKind::Literal) {
            element.sort.set(sort->literal);
        } else {
            element.sortBound = &scope.nodes.computed([&scope, sort] { return evalIn(scope, nullptr, sort); });
        }
    }
    if (ExprPtr const selection = node.prop("selection");
        selection && (selection->kind != ExprKind::Literal || !selection->literal.isNull())) {
        element.bound = &scope.nodes.computed([&scope, selection] { return evalIn(scope, nullptr, selection); });
    }
    // A literal filter is the default a stored one replaces; an expression binds the filters.
    if (std::string_view const literal = node.name("filters"); !literal.empty()) {
        table::FilterSpec filter;
        if (!glz::read_json(filter, literal)) {
            if (model.window->inferring()) {
                model.heldFilter = std::move(filter);
            } else {
                model.filter = filter;
                std::ignore = (model.window->setFilter(std::move(filter)));
            }
        }
    } else if (ExprPtr const filters = node.prop("filters")) {
        model.filtersBound = true;
        config.filtersBound = true;
        scope.nodes.effect([this, &scope, &element, filters] {
            Value const value = evalIn(scope, nullptr, filters);
            // A filter on a column the description lacks is refused: it is tried again under the next one.
            static_cast<void>(element.modelTable->revision.get());
            runtime().untracked([&] {
                ModelTable& table = *element.modelTable;
                table::FilterSpec filter;
                if (!value.isNull()) {
                    std::string const text = canonicalJson(value);
                    if (auto const failed = glz::read_json(filter, text)) {
                        report(pointerAppend(element.node->path, "filters"),
                               "`filters` is not a filter: " + glz::format_error(failed, text));
                        return;
                    }
                }
                if (table.window->inferring()) {
                    table.heldFilter = std::move(filter);
                    table.heldStored = false;
                    return;
                }
                if (filter == table.filter) {
                    return;
                }
                if (auto const set = table.window->setFilter(filter); !set) {
                    report(pointerAppend(element.node->path, "filters"),
                           "the filter is refused: " + set.error().message);
                    return;
                }
                table.filter = std::move(filter);
            });
        });
    }
    if (model.describe != nullptr) {
        model.describe->start();
    }
    // The sort the table shows: the bound one, or the table's own, which a header click and a stored state set.
    scope.nodes.effect([this, &element] {
        Value const value = tableSort(element);
        // As the filters are, a bound sort is tried again under the next description.
        if (element.sortBound != nullptr) {
            static_cast<void>(element.modelTable->revision.get());
        }
        runtime().untracked([&] {
            ModelTable& table = *element.modelTable;
            SortChain chain = sortChainOf(value);
            if (chain == table.sort) {
                return;
            }
            if (auto const set = table.window->setSort(chain); !set) {
                report(pointerAppend(element.node->path, "sort"), "the sort is refused: " + set.error().message);
                return;
            }
            table.sort = std::move(chain);
        });
    });
    if (typed) {
        model.window->setDescription(std::move(typed->description));
        if (table::TableDescription const* const now = model.window->description()) {
            model.keyColumn = now->key;
            for (table::TableColumn const& column : now->columns) {
                model.described.insert(column.info.id);
            }
        }
        modelLayoutColumns(element);
        model.bump();
    } else {
        scope.nodes.effect([this, &element] {
            Value const described = element.modelTable->describe->value();
            runtime().untracked([&] { describedTable(element, described); });
        });
        // A failed request leaves the description behind the server's: the next page that says so asks again.
        scope.nodes.effect([&element] {
            if (!element.modelTable->describe->error().isNull()) {
                element.modelTable->window->descriptionFailed();
            }
        });
    }
    // A highlight: each non-null key, once a description is held, is located in the view by a keyed fetch naming no
    // columns, which stops the one an earlier key still has in flight; a key the view lacks, or null, marks nothing.
    // A typed list action's description is held from here on.
    if (ExprPtr const highlight = node.prop("highlightKey")) {
        // The key alone: another change of what the expression reads leaves the view where the user scrolled it.
        reactive::Computed<Value> const& keyNow =
            scope.nodes.computed([&scope, highlight] { return evalIn(scope, nullptr, highlight); });
        scope.nodes.effect([this, &keyNow, &element, typedTable = typed.has_value()] {
            Value const key = keyNow.get();
            bool const described = typedTable || !element.modelTable->revision.get().empty();
            // A new query (sort, filter) moves the row: located again, the mark cleared meanwhile.
            static_cast<void>(element.modelTable->resets.get());
            // So is one whose lookup failed, once the rows load again.
            static_cast<void>(element.modelTable->relocate.get());
            runtime().untracked([&] {
                ModelTable& table = *element.modelTable;
                table.locateFailed = false;
                if (key.isNull() || !described) {
                    table.window->stopLocating();
                    table.highlight.set(std::nullopt);
                    return;
                }
                Key const shown = keyOf(key);
                table.highlight.set(std::nullopt);
                table.window->locate(
                    std::visit([](auto const& value) { return table::RowId{value}; }, shown),
                    [&table, shown](std::optional<std::int64_t> index) {
                        table.highlight.set(index && *index >= 0
                                                ? std::optional<TableHighlight>{TableHighlight{
                                                      .key = shown, .row = static_cast<std::size_t>(*index)}}
                                                : std::nullopt);
                    },
                    [&table] { table.locateFailed = true; });
            });
        });
    }
    if (!model.stateKey) {
        return;
    }
    // The first query waits for the stored state, at most `tableStateTimeout`; a state that comes later is applied
    // unless the user changed the table meanwhile.
    if (reactive::Scheduler* const scheduler = session.options().scheduler) {
        model.loadTimer = scheduler->after(session.options().tableStateTimeout,
                                           model.scope.token().guard([&model] { model.release(); }));
    }
    model.views = std::make_unique<TableViews>(*model.states, *model.stateKey, runtime().owner());
    model.config.views = model.views.get();
    loadStateAndViews(
        *model.states, *model.stateKey, *model.views, model.scope,
        [this, &element](std::optional<std::string> const& json, std::optional<std::string> const& failure) {
            storedTableState(element, json, failure);
        });
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): applies a stored table state to a model table: layout, sort, filter and groups each fit to the description and report their own refusal
void ScreenCore::storedTableState(ElementState& element, std::optional<std::string> const& json,
                                  std::optional<std::string> const& failure) {
    ModelTable& model = *element.modelTable;
    DocNode const& node = *element.node;
    bool const late = !model.waiting;
    if (failure) {
        report(node.path, "the stored state of table `" + node.id + "` could not be loaded" + reasonSuffix(*failure));
        model.release();
        return;
    }
    std::optional<table::StateDocument> stored;
    if (json) {
        auto read = table::readState(*json);
        if (!read) {
            report(node.path, "the stored state of table `" + node.id + "` is not used: " + read.error());
            model.release();
            return;
        }
        stored = std::move(*read);
    }
    // The default view stands in for a state never stored, and its sort and filters for the stored ones when the
    // user starts from it.
    std::optional<table::StateDocument> start =
        model.views != nullptr ? stateAtMount(std::move(stored), model.views->own()) : std::move(stored);
    if (!start) {
        model.release();
        return;
    }
    if (late && model.touched) {
        return;
    }
    table::StateDocument document = std::move(*start);
    // What the user changed while the state was on its way stays as they left it.
    if (model.states != nullptr && model.stateKey) {
        model.states->keepEarly(*model.stateKey, document);
    }
    // Kinds still to be inferred are placeholders: the stored filters are fitted to the kinds the first reply gives.
    if (model.window->inferring()) {
        if (!model.filtersBound && document.filters) {
            model.heldFilter = std::exchange(document.filters, std::nullopt);
            model.heldStored = true;
        }
    }
    if (table::TableDescription const* const description = model.window->description()) {
        table::FitReport fitted;
        document = table::fitState(std::move(document), *description, fitted);
        reportStoredFilters(*this, node.path, fitted);
        model.config.carried = document.carried;
    } else {
        model.storedUnfitted = true;
    }
    // A table started from the default view, with nothing stored, holds it as its state: the next change saves on
    // top of it rather than over nothing.
    if (!json && model.states != nullptr && model.stateKey) {
        model.states->start(*model.stateKey, document);
    }
    if (element.sortBound == nullptr && document.sort) {
        if (model.window->setSort(*document.sort)) {
            model.sort = *document.sort;
            element.sort.set(sortValueOf(model.sort));
        }
    }
    if (!model.filtersBound && document.filters) {
        if (model.window->setFilter(*document.filters)) {
            model.filter = *document.filters;
            model.heldFilter.reset();
        }
    }
    // A bound layout is the document's: the stored one is neither applied nor saved over it.
    bool const arranged = document.layout && model.config.bound == nullptr;
    if (arranged) {
        model.config.held = std::move(document.layout);
        model.config.version.set(model.config.version.peek() + 1);
    }
    if (document.view) {
        model.config.savedView = std::move(document.view);
        model.config.viewShared = document.viewShared;
    }
    tablePoints(element);
    if (late || !arranged) {
        model.release();
        return;
    }
    // A mounted table takes the new arrangement in a pass of its own, which tells the rows the columns it shows: the
    // first query goes after it, so it names those columns.
    runtime().owner().post(model.scope.token().guard([&model] { model.release(); }));
}

void ScreenCore::anotherInstance(ElementState& element, std::shared_ptr<ModelChannel> channel) const {
    ModelTable& model = *element.modelTable;
    runtime().batch([&] {
        // The edits first: a key they name is another record's in the instance read from now on. The drafts go; what
        // was committed goes to the record it was made on.
        std::shared_ptr<ModelGridSource> const grid = model.editGrid.lock();
        sendLeftEdits(*this, model, grid != nullptr ? grid->leaveRows() : model.edits->leaveRows());
        model.unsent = {};
        ++model.selectionGestures;
        model.viewSelection.set(std::nullopt);
        if (element.bound == nullptr) {
            session.noteWrite();
            element.selection.set(Value{ValueList{}});
        } else if (model.config.selectKeys) {
            // The document holds the keys: its handler hears that none of the old instance's rows is selected.
            runtime().untracked([&] {
                Value const selected = element.bound->peek();
                if (ValueList const* const keys = selected.asList(); keys != nullptr && !keys->empty()) {
                    model.config.selectKeys({});
                }
            });
        }
        // Nor is a row of the old instance the active one, or what a message offers to run on.
        element.activeKey.set(Value{});
        model.entryHandlers.clear();
        model.entries.set({});
        model.messageTimer.cancel();
        model.message.set({});
        model.window->setChannel(std::move(channel));
        model.instance.set(model.instance.peek() + 1);
        model.bump();
    });
}

table::StateDocument ScreenCore::refitTable(ElementState& element, table::TableDescription const& description) {
    ModelTable& model = *element.modelTable;
    TableConfig& config = model.config;
    bool const ownLayout = config.bound == nullptr;
    // What an earlier description, or none, left out goes back to its place first: a column that is described again
    // takes up its width, place, sort key and filter, and one described no more is carried from now on.
    table::StateDocument whole{.version = table::kStateVersion,
                               .layout = ownLayout ? config.held : std::nullopt,
                               .sort = model.sort,
                               .filters = model.filter,
                               .view = {},
                               .carried = config.carried};
    if (!(config.carried == table::CarriedState{})) {
        if (auto merged = table::readState(table::writeState(whole))) {
            whole = *std::move(merged);
        }
    }
    table::FitReport fitted;
    whole = table::fitState(std::move(whole), description, fitted);
    if (std::exchange(model.storedUnfitted, false)) {
        reportStoredFilters(*this, element.node->path, fitted);
    }
    config.carried = whole.carried;
    if (ownLayout && config.held && whole.layout) {
        if (!(*config.held == *whole.layout)) {
            config.held = whole.layout;
            config.version.set(config.version.peek() + 1);
        }
    }
    return whole;
}

void ScreenCore::describedTable(ElementState& element, Value const& described) {
    ModelTable& model = *element.modelTable;
    if (described.isNull()) {
        return;
    }
    table::TableDescription const* const held = model.window->description();
    std::string const before = held != nullptr ? held->revision : std::string{};
    // The filters a new revision drops are said once, at the table; a dropped sort key is not.
    if (held != nullptr) {
        table::TableDescription next;
        std::string const text = canonicalJson(described);
        if (!glz::read<glz::opts{.error_on_unknown_keys = false}>(next, text) && next.revision != before) {
            table::FitReport fitted;
            static_cast<void>(table::fitState(table::StateDocument{.version = table::kStateVersion,
                                                                   .layout = {},
                                                                   .sort = model.sort,
                                                                   .filters = model.filter,
                                                                   .view = {},
                                                                   .carried = {}},
                                              next, fitted));
            for (table::FitDrop const& drop : fitted.dropped) {
                if (drop.what == table::FitDrop::What::Filter || drop.what == table::FitDrop::What::GroupFilter ||
                    drop.what == table::FitDrop::What::Unit) {
                    report(element.node->path, "the filter on `" + drop.id +
                                                   "` is dropped: the table's new description has no such column");
                }
            }
        }
    }
    model.window->setDescription(described);
    table::TableDescription const* const now = model.window->description();
    if (now == nullptr) {
        model.bump();
        return;
    }
    model.keyColumn = now->key;
    model.described.clear();
    for (table::TableColumn const& column : now->columns) {
        model.described.insert(column.info.id);
    }
    modelLayoutColumns(element);
    table::StateDocument const whole = refitTable(element, *now);
    // The fitted sort and filters are what the rows hold now, but for those of a column described again.
    table::FitReport ignored;
    table::StateDocument const fitted = table::fitState(table::StateDocument{.version = table::kStateVersion,
                                                                             .layout = {},
                                                                             .sort = model.sort,
                                                                             .filters = model.filter,
                                                                             .view = {},
                                                                             .carried = {}},
                                                        *now, ignored);
    model.sort = fitted.sort.value_or(SortChain{});
    model.filter = fitted.filters.value_or(table::FilterSpec{});
    if (element.sortBound == nullptr && whole.sort && *whole.sort != model.sort &&
        model.window->setSort(*whole.sort)) {
        model.sort = *whole.sort;
    }
    if (!model.filtersBound && !model.window->inferring() && whole.filters && !(*whole.filters == model.filter) &&
        model.window->setFilter(*whole.filters)) {
        model.filter = *whole.filters;
    }
    if (element.sortBound == nullptr) {
        element.sort.set(sortValueOf(model.sort));
    }
    if (std::shared_ptr<ModelGridSource> const grid = model.editGrid.lock();
        grid != nullptr && model.revision.peek() != now->revision) {
        model.unsent = grid->takeUnsent();
    }
    model.revision.set(now->revision);
    model.bump();
}

void ScreenCore::inferredTable(ElementState& element) {
    ModelTable& model = *element.modelTable;
    table::TableDescription const* const description = model.window->description();
    if (description == nullptr) {
        return;
    }
    // The held filter, unless the user filtered meanwhile: a bound filter is the document's and always wins; a
    // literal or a stored one gives way only to a filter the user set, since a stored state held here arrived in
    // time and a sort or a scroll since does not undo it. Without one, the filter the rows hold, which may have been
    // compiled against the placeholders, is fitted again.
    std::optional<table::FilterSpec> held = std::exchange(model.heldFilter, std::nullopt);
    bool const stored = std::exchange(model.heldStored, false);
    bool const yields = !model.filtersBound && model.userFiltered;
    if (held && yields) {
        held.reset();
    }
    table::FilterSpec filter = held ? *held : model.window->filter();
    bool const fromStore = held && stored;
    table::FitReport fitted;
    table::StateDocument const document = table::fitState(
        table::StateDocument{
            .version = table::kStateVersion, .layout = {}, .sort = {}, .filters = filter, .view = {}, .carried = {}},
        *description, fitted);
    for (table::FitDrop const& drop : fitted.dropped) {
        if (drop.what == table::FitDrop::What::Filter || drop.what == table::FitDrop::What::GroupFilter) {
            report(element.node->path,
                   std::string{fromStore ? "the stored filter" : "the filter"} + " on `" + drop.id +
                       "` is not applied: " +
                       (drop.carried ? "the table has no such column" : "it does not apply to the column's kind"));
        }
    }
    if (fromStore) {
        model.config.carried.filters.insert(document.carried.filters.begin(), document.carried.filters.end());
        std::ranges::copy(document.carried.groupFilters, std::back_inserter(model.config.carried.groupFilters));
    }
    filter = document.filters.value_or(table::FilterSpec{});
    if (filter == model.window->filter()) {
        model.filter = std::move(filter);
        return;
    }
    if (auto const set = model.window->setFilter(filter); !set) {
        report(pointerAppend(element.node->path, "filters"), "the filter is refused: " + set.error().message);
        return;
    }
    model.filter = std::move(filter);
}

void ScreenCore::tableGesture(ElementState& element) {
    if (element.rowsTable != nullptr) {
        element.rowsTable->touched = true;
        tableMessage(element, {});
        return;
    }
    if (element.modelTable == nullptr) {
        return;
    }
    element.modelTable->touched = true;
    tableMessage(element, {});
}

void ScreenCore::rowsTableMessage(RowsTable& rows, std::string text) const {
    if (text.empty()) {
        rows.messageTimer.cancel();
        rows.message.set({});
        return;
    }
    if (rows.status == false) {
        if (host != nullptr) {
            static_cast<void>(host->notify(text, "warning"));
        }
        return;
    }
    rows.message.set(text);
    rows.messageTimer.cancel();
    if (reactive::Scheduler* const scheduler = session.options().scheduler) {
        rows.messageTimer =
            scheduler->after(kStatusMessageHold, rows.scope.token().guard([&rows, shown = std::move(text)] {
                if (rows.message.peek() == shown) {
                    rows.message.set({});
                }
            }));
    }
}

void ScreenCore::tableMessage(ElementState& table, std::string text) {
    if (RowsTable* const rows = table.rowsTable.get()) {
        rowsTableMessage(*rows, std::move(text));
        return;
    }
    if (GridTable* const grid = table.gridTable.get()) {
        grid->entryHandlers.clear();
        grid->entries.set({});
        grid->messageTimer.cancel();
        grid->message.set(text);
        if (reactive::Scheduler* const scheduler = session.options().scheduler;
            scheduler != nullptr && !text.empty()) {
            grid->messageTimer = scheduler->after(kStatusMessageHold, grid->scope.token().guard([grid, shown = text] {
                if (grid->message.peek() == shown) {
                    grid->message.set({});
                    grid->entries.set({});
                    grid->entryHandlers.clear();
                }
            }));
        }
        return;
    }
    ModelTable* const model = table.modelTable.get();
    if (model == nullptr) {
        return;
    }
    model->entryHandlers.clear();
    model->entries.set({});
    if (text.empty()) {
        model->messageTimer.cancel();
        model->message.set({});
        return;
    }
    if (!model->statusShown) {
        if (host != nullptr) {
            static_cast<void>(host->notify(text, "warning"));
        }
        return;
    }
    model->message.set(text);
    model->messageTimer.cancel();
    if (reactive::Scheduler* const scheduler = session.options().scheduler) {
        model->messageTimer =
            scheduler->after(kStatusMessageHold, model->scope.token().guard([model, shown = std::move(text)] {
                if (model->message.peek() == shown) {
                    model->message.set({});
                    model->entries.set({});
                    model->entryHandlers.clear();
                }
            }));
    }
}

void ScreenCore::tableMessage(ElementState& table, std::string text,
                              std::vector<std::pair<StatusEntry, std::function<void()>>> entries) {
    tableMessage(table, std::move(text));
    if (GridTable* const grid = table.gridTable.get()) {
        if (grid->message.peek().empty()) {
            return;
        }
        std::vector<StatusEntry> shown;
        for (auto& [entry, handler] : entries) {
            grid->entryHandlers.insert_or_assign(entry.id, std::move(handler));
            shown.push_back(std::move(entry));
        }
        grid->entries.set(std::move(shown));
        return;
    }
    ModelTable* const model = table.modelTable.get();
    if (model == nullptr || !model->statusShown || model->message.peek().empty()) {
        return;
    }
    std::vector<StatusEntry> shown;
    for (auto& [entry, handler] : entries) {
        model->entryHandlers.insert_or_assign(entry.id, std::move(handler));
        shown.push_back(std::move(entry));
    }
    model->entries.set(std::move(shown));
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): derives each point of a table element in document order, each reading the element's config and engine
void ScreenCore::tablePoints(ElementState& table) {
    ModelTable const* const model = table.modelTable.get();
    // A table over `rows` that keeps a state shows its layout at a `columns` point and its saved view's name at a
    // `saved` one, as a model-backed table does.
    RowsTable const* const rows = model == nullptr && table.rowsTable != nullptr && table.rowsTable->stateKey &&
                                          table.node != nullptr && table.node->kind == "table"
                                      ? table.rowsTable.get()
                                      : nullptr;
    if ((model == nullptr && rows == nullptr) || table.node == nullptr) {
        return;
    }
    TableConfig const& config = model != nullptr ? model->config : rows->config;
    ValueRecord next = prefs.peek();
    bool changed = false;
    for (auto const& [name, point] : doc().customize) {
        // A point without `of` names no table, an id-less one included.
        if (point.of.empty() || point.of != table.node->id || (point.kind != "columns" && point.kind != "saved")) {
            continue;
        }
        Value value;
        if (point.kind == "saved") {
            value = config.savedView ? Value{*config.savedView} : Value{};
        } else if (config.held) {
            auto const json = parseJson(::morph::json::write(*config.held).value_or("null"));
            auto read = json ? valueFromJson(*json) : std::expected<Value, std::string>{Value{}};
            value = read ? std::move(*read) : Value{};
        } else {
            continue;
        }
        if (auto const held = next.find(name); held == next.end() || held->second != value) {
            next.insert_or_assign(name, std::move(value));
            changed = true;
        }
    }
    if (changed) {
        prefs.set(std::move(next));
    }
}

std::optional<bool> ScreenCore::tablePoint(CustomizePoint const& point, Value const& value) {
    if (point.kind != "columns" && point.kind != "saved") {
        return std::nullopt;
    }
    // A point without `of` names no table. A model-backed table, and a table over `rows` that keeps a state, hold both
    // points' values in that state.
    if (point.of.empty()) {
        return std::nullopt;
    }
    auto const found = std::ranges::find_if(modelTables, [&point](ElementState const* element) {
        if (element->node == nullptr || element->node->id != point.of) {
            return false;
        }
        return element->modelTable != nullptr ||
               (element->rowsTable != nullptr && element->rowsTable->stateKey && element->node->kind == "table");
    });
    if (found == modelTables.end()) {
        return std::nullopt;
    }
    ModelTable* const model = (*found)->modelTable.get();
    RowsTable* const rows = model == nullptr ? (*found)->rowsTable.get() : nullptr;
    TableConfig& config = model != nullptr ? model->config : rows->config;
    table::StateDocument changed;
    StateParts part = StateParts::Layout;
    if (point.kind == "saved") {
        std::string const* const name = value.asString();
        if (name == nullptr && !value.isNull()) {
            return false;
        }
        config.savedView = name == nullptr ? std::nullopt : std::optional<std::string>{*name};
        config.viewShared = false;
        changed.view = config.savedView;
        part = StateParts::View;
    } else {
        table::ColumnLayoutValue layout;
        if (glz::read_json(layout, canonicalJson(value))) {
            return false;
        }
        config.held = std::move(layout);
        config.version.set(config.version.peek() + 1);
        changed.layout = config.held;
        // What is stored for the columns this session does not see stays.
        changed.carried = config.carried;
    }
    std::optional<table::TableStateKey> const& key = model != nullptr ? model->stateKey : rows->stateKey;
    TableStates* const states = model != nullptr ? model->states : rows->states;
    (model != nullptr ? model->touched : rows->touched) = true;
    if (key) {
        states->changed(*key, changed, part);
    }
    return true;
}

std::size_t ScreenCore::tableRowScopes(ElementState const& table) {
    return table.modelTable == nullptr ? 0 : table.modelTable->rowScopes.size();
}

void ScreenCore::tableSaveFailed(table::TableStateKey const& key, table::SaveResult const& result) {
    std::string const text = result.reason.empty() ? std::string{"The table's arrangement could not be saved"}
                                                   : "The table's arrangement could not be saved: " + result.reason;
    std::vector<ElementState*> tables;
    for (ElementState* const element : modelTables) {
        std::optional<table::TableStateKey> const* const held =
            element->modelTable != nullptr ? &element->modelTable->stateKey
            // NOLINTNEXTLINE(readability-avoid-nested-conditional-operator): a two-way fall-through over the element's table kinds, in the order they are wired
            : element->rowsTable != nullptr ? &element->rowsTable->stateKey
                                            : nullptr;
        if (held != nullptr && *held == key) {
            tables.push_back(element);
        }
    }
    for (ElementState* const table : tables) {
        tableMessage(*table, text);
    }
}

[[nodiscard]] std::vector<table::TableColumn const*> arrangedColumns(DocNode const& node,
                                                                     table::TableDescription const& description) {
    std::vector<std::string> const companions = table::companionColumns(description);
    std::vector<table::TableColumn const*> out;
    if (auto const parts = node.partList("columns"); !parts.empty()) {
        for (DocNodePtr const& part : parts) {
            auto const found =
                std::ranges::find(description.columns, part->id,
                                  [](table::TableColumn const& column) -> auto const& { return column.info.id; });
            if (found != description.columns.end() && !std::ranges::binary_search(companions, part->id)) {
                out.push_back(&*found);
            }
        }
        return out;
    }
    for (table::TableColumn const& column : description.columns) {
        if (!std::ranges::binary_search(companions, column.info.id)) {
            out.push_back(&column);
        }
    }
    return out;
}

}  // namespace morph::ui::detail
