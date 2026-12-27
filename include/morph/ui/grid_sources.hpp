// SPDX-License-Identifier: Apache-2.0

#pragma once

/// @file ui/grid_sources.hpp
/// @brief The grid sources that edit through a form: `FormGridSource` is a grid of a form's `ObjectArray` field, and
///        `makeFormGrid` the node that shows one; `FixedGridSource` is a fixed grid, whose rows a standard fixes and
///        whose cells are each a field of their own; `ModelGridSource` is the cells of a model's table, edited through
///        its edit actions' forms.
///
/// Kept apart from `ui/grid.hpp` because each of them needs the forms engine, which costs every translation unit that
/// includes it; the controller and `GridSource` do not.
///
/// Specified in `docs/spec/table/editing.md`.

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <morph/export.hpp>
#include <morph/table/edits.hpp>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include "form_rows.hpp"
#include "grid.hpp"

namespace morph::ui {

/// @brief One column of a grid of a form: a member of the row type it edits, or a display column.
struct GridColumn {
    /// @brief The column's id (`TableColumn::id`).
    std::string id;
    /// @brief The header's text.
    std::string label;
    /// @brief The member of the row type the column edits; empty for a display column, or one with `fieldOf`.
    std::string field;
    /// @brief A display column's text for a row; read only while `field` and `fieldOf` are empty.
    std::function<std::string(forms::RowState const&)> value;
    /// @brief The member the column edits in a row, when it varies by row: the record decides a value's kind. Tracked.
    ///        A name that is no member leaves the row's cell with no field, so it is read-only.
    std::function<std::string(forms::RowState const&)> fieldOf;
    /// @brief The entry places of the row's member, which are also its wire `dp`; nothing keeps the field's. Tracked.
    std::function<std::optional<std::uint32_t>(forms::RowState const&)> decimals;
    /// @brief The unit the row's member is entered in, an id of its `FieldSpec::units`: applied, converting the draft
    ///        as the editor's unit select does, when it first gives a unit for the row or gives another one, so a unit
    ///        the user picks afterwards stays; nothing, or an id the field does not have, after a unit restores the
    ///        field's entry unit. The first unit a loaded row's member takes, while the overlay had given none before,
    ///        counts as loaded (`forms::FormSession::switchUnitsAsLoaded`): the cell is not modified by it, and a
    ///        revert returns to it. Tracked.
    std::function<std::optional<std::string>(forms::RowState const&)> unit;
    /// @brief Whether the row's cell is read-only beyond its field (`CellFacts::overlayReadOnly`). Tracked.
    std::function<bool(forms::RowState const&)> readonly;
    /// @brief The options the row's member offers, as their values' JSON literals, narrowing a choice's; nothing
    ///        offers every option. Tracked.
    std::function<std::optional<std::vector<std::string>>(forms::RowState const&)> options;
    /// @brief The row's member's placeholder; empty keeps the field's. Tracked.
    std::function<std::string(forms::RowState const&)> placeholder;
    /// @brief How the column shows a cell that edits a member, beyond its places, which are the member's.
    table::ColumnDisplay display;
};

/// @brief The rows of a grid of a form: the engine's view over a `FormRowsSource`, less the rows added since the sort
///        or the filter last changed, which follow it in the order they were added and pass the filter until it
///        changes, and less the row `hold` holds, which keeps the place it had and passes the filter until it is let
///        go. With no sort and no filter the view is the array's order, an inserted row in its place.
///
/// A grid of a form runs no action per row: its `states()` hold nothing, and `moveKey` does nothing, since a form
/// row's key never changes.
class MORPH_API GridRows final : public TableRows, private table::ChangeListener {
public:
    /// @brief Rows over a form's collection.
    /// @param source The collection's rows. Must not be null.
    /// @throws std::invalid_argument when @p source is null.
    explicit GridRows(std::shared_ptr<FormRowsSource> source);

    GridRows(GridRows const&) = delete;
    GridRows& operator=(GridRows const&) = delete;
    GridRows(GridRows&&) = delete;
    GridRows& operator=(GridRows&&) = delete;

    /// @brief Stops hearing the source; the engine goes first.
    ~GridRows() override;

    /// @brief The source.
    /// @return It.
    [[nodiscard]] FormRowsSource& source() const noexcept { return *_source; }

    /// @brief Takes in the field's rows as they are now, and the engine the change at once, so the view read next is
    ///        the field's.
    void sync();

    /// @brief Every row of the view, counted exactly.
    /// @return The total.
    [[nodiscard]] TableTotal total() const override;

    /// @brief The row at a view index.
    /// @param index The view index.
    /// @return The row; nothing past the view.
    [[nodiscard]] std::optional<TableRowRef> row(std::int64_t index) const override;

    /// @brief No level: every cell of a form is here.
    /// @param index Unused.
    /// @return Nothing unloaded.
    [[nodiscard]] table::UnloadedLevels unloadedLevels(std::int64_t index) const override;

    /// @brief Does nothing: every row is present.
    /// @param first   Unused.
    /// @param count   Unused.
    /// @param columns Unused.
    void visible(std::int64_t first, std::int64_t count, std::span<std::string const> columns) override;

    /// @brief The keys of a range of view rows, at once.
    /// @param first The first view row.
    /// @param count The rows.
    /// @return The keys; `InvalidSpec` for a range outside the view.
    async::Completion<std::expected<std::vector<table::RowId>, table::TableError>> keysOf(std::int64_t first,
                                                                                          std::int64_t count) override;

    /// @brief Finds a key's view index.
    /// @param key  The row's key.
    /// @param stop Once a stop is requested, @p done is not called.
    /// @param done Called on the owner with the index, or nothing when the view lacks the key.
    void locateRow(table::RowId key, ::core::async::StopToken stop,
                   std::function<void(RowLocation const&)> done) override;

    /// @brief Rows by key, from the engine.
    /// @param keys    The keys.
    /// @param columns The columns.
    /// @return The engine's answer.
    async::Completion<std::expected<std::vector<FetchedRow>, table::TableError>> fetchRows(
        std::vector<table::RowId> keys, std::vector<std::string> columns) override {
        return _engine->fetchRows(std::move(keys), std::move(columns));
    }

    /// @brief Sets the sort: the rows added since the last sort or filter change join the order.
    /// @param sort The keys.
    /// @return The engine's error, or nothing.
    std::expected<void, table::TableError> setSort(SortChain sort) override;

    /// @brief Sets the filter: the rows added since the last sort or filter change join the view or leave it.
    /// @param filter The filter.
    /// @return The engine's error, or nothing.
    std::expected<void, table::TableError> setFilter(table::FilterSpec filter) override;

    /// @brief A column's distinct values, from the engine.
    /// @param request The request.
    /// @return The engine's answer.
    async::Completion<std::expected<table::DistinctValues, table::TableError>> distinctValues(
        table::DistinctRequest request) override {
        return _engine->distinctValues(std::move(request));
    }

    /// @brief The counts: the view's rows, and the engine's source and pending state.
    /// @return The counts.
    [[nodiscard]] TableCountsView counts() const override;

    /// @brief No row of a form is busy or failed.
    /// @return The empty states.
    [[nodiscard]] RowStates& states() override { return _states; }

    /// @brief No row of a form is busy or failed.
    /// @return The empty states.
    [[nodiscard]] RowStates const& states() const override { return _states; }

    /// @brief Does nothing: a form row's key never changes.
    /// @param from Unused.
    /// @param target   Unused.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): (`from`, `target`): the old key first, as every `moveKey` caller and override reads it
    void moveKey(table::RowId const& from, table::RowId const& target) override;

    /// @brief Sets the one receiver of the view's changes.
    /// @param handler The receiver; empty to stop receiving.
    void onChange(std::function<void(table::ViewChange const&)> handler) override { _onChange = std::move(handler); }

    /// @brief Holds a row where it is in the view, and in it, whatever its values do to the sort and the filter, until
    ///        another row is held or none: the row an editor is open on stays under the editor. Letting it go puts it
    ///        where the sort and the filter place it.
    /// @param key The row to hold; nothing lets the held row go.
    void hold(std::optional<table::RowId> key);

    /// @brief Whether a sort orders the view.
    /// @return `true` while the sort is not empty.
    [[nodiscard]] bool sorted() const noexcept { return _sorted; }

    /// @brief Groups the rows (`FormRowsSource::setGroup`) and takes the change in at once, so a sort that names
    ///        `kGroupRunColumn` is accepted from the next call.
    /// @param groupBy A row's group value; empty: no groups.
    void setGroup(std::function<Value(forms::RowState const&)> groupBy);

    /// @brief The row `hold` holds.
    /// @return Its key; nothing while none is held.
    [[nodiscard]] std::optional<table::RowId> const& held() const noexcept { return _held; }

    /// @brief Where a key is in the view.
    /// @param key The key.
    /// @return Its view index, or nothing.
    [[nodiscard]] std::optional<std::size_t> positionOf(table::RowId const& key) const;

private:
    // A view row: its key, and its place in the engine's view, if it has one.
    struct Item {
        std::optional<std::size_t> engine;
        table::RowId key;
    };

    [[nodiscard]] static std::shared_ptr<FormRowsSource> checked(std::shared_ptr<FormRowsSource> source);

    // A row added while the view is ordered is shown at its end until the order next changes.
    void rowsChanged(table::RowChange const& change) override;

    // The view's keys, in order.
    [[nodiscard]] std::vector<table::RowId> keys() const;

    // Builds the view again and tells it when the engine took a change in and said nothing: the engine speaks for the
    // rows it shows, not for an added or held row its filter rejects, nor for a run's heading record.
    void settle();

    // The view: the engine's rows but the added ones and the held one, then the added ones still in the source, and
    // the held one at its place.
    void rebuild();

    // The record of an added row the filter rejects, built from the source's snapshot and kept until it changes.
    [[nodiscard]] RowRecord const* heldRecord(table::RowId const& key) const;

    std::shared_ptr<FormRowsSource> _source;
    std::unique_ptr<EngineRows> _engine;
    std::function<void(table::ViewChange const&)> _onChange;
    // Sets the engine's order or filter by @p apply, and tells a reset when only the rows shown past it went.
    std::expected<void, table::TableError> arranged(
        std::function<std::expected<void, table::TableError>()> const& apply);
    static std::unordered_set<table::RowId> keysOf(table::RowSnapshot const& rows);

    std::vector<table::RowId> _appended;
    // Every row's key as of the last change while sorted or filtered: what a reset's new rows are told by.
    std::unordered_set<table::RowId> _known;
    // Whether the engine told a change since `arranged` began.
    bool _told = false;
    std::vector<Item> _items;
    std::unordered_map<table::RowId, std::size_t> _positions;
    mutable std::unordered_map<table::RowId, RowRecord> _records;
    RowStates _states;
    bool _sorted = false;
    bool _filtered = false;
    std::optional<table::RowId> _held;
    std::size_t _heldAt = 0;
    bool _aligned = true;
    // Whether the source changed and the engine has not told a change since; whether a turn that settles it is posted.
    bool _unheard = false;
    bool _settlePosted = false;
    async::CallbackScope _alive;
};

/// @brief The formatting a form's values are shown in, read from its options when called: a later
///        `forms::FormSession::setFormat` is read by the next call.
/// @param form The form.
/// @return `{locale: options().bcp47, numeric: options().locale, datePattern, dateTimePattern, utcOffsetMinutes:
///         options().displayOffsetMinutes}`.
[[nodiscard]] MORPH_API FormatContext formatOf(forms::FormSession const& form);

namespace detail {

/// @brief Applies a `unit` overlay to a field: only when it first gives a unit, or gives another one than it last did,
///        since the overlay is read again on every change and a unit the user then picks in the editor must stay. It
///        switches as the editor does, converting the draft; no unit, or one the field does not have, after a unit
///        restores the field's entry unit. The first unit a field is given is part of how it is shown as loaded: it
///        goes to @p asLoaded, so the cell is not modified by it and a revert returns to it. A unit the field already
///        holds is not switched to, so applying the overlay again writes nothing.
/// @param applied  The unit the overlay last gave each field, by path; updated.
/// @param state    The field.
/// @param unit     The unit the overlay gives now, an id of the field's units; nothing for none.
/// @param asLoaded The fields whose first unit is switched as loaded, with the unit's index, after the caller's walk.
MORPH_API void applyUnitOverlay(std::unordered_map<std::string, std::optional<std::string>>& applied,
                                forms::FieldState& state, std::optional<std::string> const& unit,
                                std::vector<std::pair<forms::FieldState*, std::size_t>>& asLoaded);

/// @brief A field's cell text as a grid shows it. Tracked.
/// @param state  The field.
/// @param column The column's id.
/// @param format How values are shown.
/// @param display How the column shows its cells; its `decimals` are not read.
/// @return The draft while not encoding, `display.empty` while blank, else the value at the places the field takes:
///         its `places()`, its `x-decimalPlaces`, its display places, or none for an integer. An amount entered in
///         another unit than the canonical one is shown in that unit, at its places, and named: `1.5 kg`.
[[nodiscard]] MORPH_API std::string fieldText(forms::FieldState& state, std::string_view column,
                                              FormatContext const& format, table::ColumnDisplay const& display = {});

/// @brief What a character typed on a cell of a field is: text for its draft, the start of a date, or, on a choice,
///        only a reason to open the editor.
/// @param field The field; `nullptr` takes text.
/// @return What it is.
[[nodiscard]] MORPH_API GridSource::Typing typingOf(forms::FieldState const* field);

/// @brief A field's text for the clipboard, which `pasteField` reads back as the same value: the text of `fieldText`
///        with no column display, an amount of a field with several units always naming its unit; a list's and a
///        date's draft; a choice whose text spells another literal, as its own literal. Tracked.
/// @param state  The field.
/// @param column The column's id.
/// @param format How values are shown.
/// @return The text.
[[nodiscard]] MORPH_API std::string copiedText(forms::FieldState& state, std::string_view column,
                                               FormatContext const& format);

/// @brief Writes pasted text into a field as the draft its kind takes: an option by its literal, its text or its
///        label; an amount that names one of the field's units, in that unit; anything else as it is.
///        A user action.
/// @param state  The field.
/// @param text   The text.
/// @param locale The numbers of the locale the text is written in.
MORPH_API void pasteField(forms::FieldState& state, std::string text, render::NumericLocale const& locale);

}  // namespace detail

/// @brief A grid of a form's `ObjectArray` field: its rows are the field's, and each cell is a member's field.
///
/// Every row of a form is fetched, so `keyAt` is never empty below `rowCount`. A cell's text is its draft while blank
/// or not encoding, else its value shown at the places its field takes.
class MORPH_API FormGridSource final : public GridSource {
public:
    /// @brief A grid of a form's collection.
    /// @param form      The form. Borrowed: it must outlive the source.
    /// @param arrayPath The collection's path.
    /// @param columns   The columns, each id once.
    /// @param format    How values are shown.
    /// @throws std::out_of_range when no field has @p arrayPath.
    /// @throws std::invalid_argument when the field is not a collection, or a column's `field` names no member.
    FormGridSource(forms::FormSession& form, std::string arrayPath, std::vector<GridColumn> columns,
                   FormatContext format);

    FormGridSource(FormGridSource const&) = delete;
    FormGridSource& operator=(FormGridSource const&) = delete;
    FormGridSource(FormGridSource&&) = delete;
    FormGridSource& operator=(FormGridSource&&) = delete;

    /// @brief Removes the commit `onBeforeSubmit` registered.
    ~FormGridSource() override;

    /// @brief The rows of the view; the field's rows are taken in first.
    /// @return The count.
    [[nodiscard]] std::size_t rowCount() const override;

    /// @brief The key at a view position; the field's rows are taken in first.
    /// @param viewRow The position.
    /// @return The key; empty past the view.
    [[nodiscard]] std::optional<Key> keyAt(std::size_t viewRow) const override;

    /// @brief Where a key is in the view; the field's rows are taken in first.
    /// @param key The key.
    /// @return The position, or nothing.
    [[nodiscard]] std::optional<std::size_t> positionOf(Key const& key) const override;

    /// @brief Whether the view as last laid out has a key's row.
    /// @param key The key.
    /// @return True when it has.
    [[nodiscard]] bool showsRow(Key const& key) const override { return _rows->positionOf(key).has_value(); }

    /// @brief The visible columns in layout order.
    /// @return The ids, as `setLayout` gave them; every column in declared order before it.
    [[nodiscard]] std::vector<std::string> columns() const override { return _layout; }

    /// @brief Shows the cells in another formatting from now on: a mounted cell's text follows.
    /// @param format How values are shown.
    void setFormat(FormatContext format);

    /// @brief Sets the visible columns in layout order: what the walk follows.
    /// @param visible The column ids.
    void setLayout(std::vector<std::string> visible);

    /// @brief A cell's field: the member its column names, or the one `GridColumn::fieldOf` names for the row.
    ///        Tracked through `fieldOf`.
    /// @param row    The row's key.
    /// @param column The column's id.
    /// @return The field; null for a display column, an unknown column, a row the field does not hold, or a name
    ///         `fieldOf` gives that is no member.
    [[nodiscard]] forms::FieldState* field(Key const& row, std::string_view column) const;

    /// @brief A row by its key.
    /// @param row The row's key.
    /// @return The row; null for one the field does not hold.
    [[nodiscard]] forms::RowState* rowOf(Key const& row) const { return _rowsSource->row(row); }

    /// @brief The forms control of the cell's field.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The editor; a muted text for a cell with no field.
    [[nodiscard]] Node editor(Key const& key, std::string_view column) override;

    /// @brief Whether the cell's field is a Boolean.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return `true` for a Boolean.
    [[nodiscard]] bool toggles(Key const& key, std::string_view column) const override;

    /// @brief What a character typed on the cell is, by its field's kind (`detail::typingOf`).
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return What it is.
    [[nodiscard]] Typing typing(Key const& key, std::string_view column) const override;

    /// @brief `cellReadOnly` over the cell's field. Tracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return `true` when read-only.
    [[nodiscard]] bool readOnly(Key const& key, std::string_view column) const override;

    /// @brief Whether another row's span covers a cell: the rows below the spanning cell's, up to its `rows`, and
    ///        the columns `cutColumns` gives it over the layout. Spans apply only while the grid is unsorted and under
    ///        its windowing thresholds (`Virtualization`'s defaults). Untracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return `true` when covered; the spanning cell itself is not.
    [[nodiscard]] bool covered(Key const& key, std::string_view column) const override;

    /// @brief The spans a row gives while spans apply, each cut over the layout.
    /// @param key The row's key.
    /// @return The spans; none while the grid is sorted or past its thresholds.
    [[nodiscard]] std::vector<CellSpan> spans(Key const& key) const override;

    /// @brief Whether `setSpans` gave spans.
    /// @return `true` once it did.
    [[nodiscard]] bool spanning() const override { return static_cast<bool>(_spansOf); }

    /// @brief Gives the rows' spans: each row's cells that cover the cells below and beside them.
    /// @param spansOf A row's spans, read untracked; empty: no spans.
    void setSpans(std::function<std::vector<CellSpan>(forms::RowState const&)> spansOf);

    /// @brief The cell's draft. Untracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The draft.
    [[nodiscard]] std::string draft(Key const& key, std::string_view column) const override;

    /// @brief The unit the cell's draft is entered in. Untracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The index into its field's units; 0 for a cell with no field or no units.
    [[nodiscard]] std::size_t draftUnit(Key const& key, std::string_view column) const override;

    /// @brief The cell's text: a display column's value, a draft while blank or not encoding, else the value at the
    ///        field's places. Tracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The text.
    [[nodiscard]] std::string text(Key const& key, std::string_view column) const override;

    /// @brief The cell's text for the clipboard (`detail::copiedText`). Tracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The text.
    [[nodiscard]] std::string copied(Key const& key, std::string_view column) const override;

    /// @brief Writes pasted text into the cell's field (`detail::pasteField`); does nothing for a cell with none.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @param text   The text.
    void pasted(Key const& key, std::string_view column, std::string text) override;

    /// @brief Why the cell's value is refused: its draft does not encode, or the last submission refused it. Tracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The forms error's message, else the refusal's; empty for none.
    [[nodiscard]] std::optional<std::string> error(Key const& key, std::string_view column) const override;

    /// @brief Writes a user's draft into the cell's field.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @param draft  The draft.
    void write(Key const& key, std::string_view column, std::string draft) override;

    /// @brief An edit is meant: the form's derived values follow (`forms::FormSession::noteCommit`), then the observer
    ///        `onCommitted` gave is told.
    void committed() override;

    /// @brief A cell's editor opened: its field fetches its options from now on (`forms::FieldState::openOptions`).
    /// @param key    The row's key.
    /// @param column The column's id.
    void editorOpened(Key const& key, std::string_view column) override;

    /// @brief A cell's editor closed without a commit: its field goes back to the unit it was entered in when the
    ///        editor opened, then to the draft it had then, so a unit switched in the editor does not reread the
    ///        draft.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @param kept   The draft the cell had when its editor opened.
    void editorCancelled(Key const& key, std::string_view column, std::string kept) override;

    /// @brief Writes into one cell what another cell of its column holds: the draft, in the unit the first cell is
    ///        entered in, the target switched to that unit first.
    /// @param from   The row whose cell is copied.
    /// @param destination The row whose cell takes it.
    /// @param column The column's id.
    /// @return `true` when the cell's unit or draft changed.
    bool copyCell(Key const& from, Key const& destination, std::string_view column) override;

    /// @brief Whether the form's derived values are the last ones loaded before a failure. Tracked.
    /// @return `forms::FormSession::deriveFailing`: from a failed round until a round succeeds, a retry in flight
    ///         included.
    [[nodiscard]] bool deriveFailed() const override { return _form->deriveFailing(); }

    /// @brief Makes one more round of the form's derived values (`forms::FormSession::recalculate`).
    void recalculate() override { _form->recalculate(); }

    /// @brief A form's collection takes rows.
    /// @return `true`.
    [[nodiscard]] bool rowsEditable() const override { return !_rowsSource->array().readonly().get(); }

    /// @brief How many rows the collection holds. Tracked.
    /// @return The count.
    [[nodiscard]] std::size_t heldRows() const override { return _rowsSource->array().rows().size(); }

    /// @brief The collection's `minItems` and `maxItems`.
    /// @return `{minItems or 0, maxItems}`.
    [[nodiscard]] std::pair<std::size_t, std::optional<std::size_t>> bounds() const override;

    /// @brief Appends a blank row to the collection (`forms::FieldState::addRow`), below `maxItems`.
    /// @return The new row's key; nothing at `maxItems`.
    std::optional<Key> appendRow() override;

    /// @brief Inserts a blank row into the collection before the row at a view position, below `maxItems`: at that
    ///        row's place in the record, which the view shows there while it is neither sorted nor filtered.
    /// @param position The view position; at or past `rowCount()` the row is appended.
    /// @return The new row's key; nothing at `maxItems`.
    std::optional<Key> insertRow(std::size_t position) override;

    /// @brief Inserts a blank row into the collection next to a row, below `maxItems`, by the row's place in the
    ///        record: sorting or filtering the grid never changes where it lands.
    /// @param row   The row's key.
    /// @param below `true` to insert after the row, `false` before it.
    /// @return The new row's key; nothing at `maxItems`, or for a key the collection does not hold.
    std::optional<Key> insertBeside(Key const& row, bool below) override;

    /// @brief Removes rows from the collection in one change (`forms::FieldState::removeRows`), kept until the next
    ///        removal for `undoRemove`.
    /// @param keys The rows' keys.
    /// @return `true` when one of them was not blank.
    bool removeRows(std::span<Key const> keys) override;

    /// @brief Puts the rows the last `removeRows` took back where they stood (`forms::FieldState::restoreRows`), while
    ///        the collection holds what it held after the removal; after any change it does nothing.
    void undoRemove() override;

    /// @brief Calls @p observer at the end of each `committed`: a test seam.
    /// @param observer The observer; empty for none.
    void onCommitted(std::function<void()> observer) { _committed = std::move(observer); }

    /// @brief The cell's marks: read-only, modified, and not encoding; a computed or derived member's cell muted while
    ///        a round of derived values is in flight, and stale from a failed round until a round succeeds. Tracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The marks.
    [[nodiscard]] CellMarks marks(Key const& key, std::string_view column) const override;

    /// @brief The key a grid's record holds in `#key`.
    /// @param record The record.
    /// @return The key; empty for a record without one.
    [[nodiscard]] std::optional<Key> keyOf(Value const& record) const override;

    /// @brief `forms::FormSession::rowModified` of the row. Tracked.
    /// @param key The row's key.
    /// @return `true` when modified.
    [[nodiscard]] bool rowModified(Key const& key) const override;

    /// @brief The grid's rows.
    /// @return They.
    [[nodiscard]] GridRows& view() override { return *_rows; }

    /// @brief Holds the row an editor is open on in the view (`GridRows::hold`).
    /// @param key The row's key, or nothing to let it go.
    void holdRow(std::optional<Key> key) override { _rows->hold(std::move(key)); }

    /// @brief Restores the cell's loaded value.
    /// @param key    The row's key.
    /// @param column The column's id.
    void revertCell(Key const& key, std::string_view column) override;

    /// @brief Restores the row's loaded values; a row added since the load is removed.
    /// @param key The row's key.
    void revertRow(Key const& key) override;

    /// @brief A form's cells are put back to what the form loaded.
    /// @return `true`.
    [[nodiscard]] bool reverts() const override { return true; }

    /// @brief Registers @p commit with the form's submit for the source's life, so the form's submit ends an open edit
    ///        first.
    /// @param commit The commit.
    void onBeforeSubmit(std::function<void()> commit);

    /// @brief How many cells of the grid's columns are modified. Tracked.
    /// @return The count.
    [[nodiscard]] std::size_t modifiedCount() const {
        return countCells([this](forms::FieldState const& state) { return _form->modified(state.path()); });
    }

    /// @brief How many rows are modified. Tracked.
    /// @return The count.
    [[nodiscard]] std::size_t modifiedRows() const;

    /// @brief How many cells of the grid's columns do not encode, or were refused. Tracked.
    /// @return The count.
    [[nodiscard]] std::size_t errorCount() const;

    /// @brief The grid's columns.
    /// @return They, as given.
    [[nodiscard]] std::vector<GridColumn> const& gridColumns() const noexcept { return _columns; }

    /// @brief A cell as its column's filter reads it: the cell of the column's kind and the column. Tracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The cell and its column, the column's id that of the rows' column; nothing for a display column or a
    ///         row the field does not hold.
    [[nodiscard]] std::optional<std::pair<table::Cell, table::TableColumn>> filterCell(Key const& key,
                                                                                       std::string_view column) const;

private:
    // Whether the collection holds `maxItems` rows already.
    [[nodiscard]] bool atMost() const;

    [[nodiscard]] GridColumn const* columnOf(std::string_view columnId) const;

    // A column with an edit: a member it names, or one per row.
    [[nodiscard]] static bool edits(GridColumn const& column) { return column.fieldOf || !column.field.empty(); }

    // The member a column edits in a row; null for none.
    [[nodiscard]] static forms::FieldState* memberOf(GridColumn const& column, forms::RowState const& row);

    // The columns' overlays per row, onto each row's member: its places, its entry unit, its options and its
    // placeholder. Rerun when a row, an overlay's reads or the member a row's column edits changes.
    // NOLINTNEXTLINE(readability-function-cognitive-complexity): applies each column's overlay to each row's member in one pass over the rows; the places, entry unit, options and placeholder steps read the same row state
    void applyOverlays();

    // A row's `unit` overlay onto its member (`detail::applyUnitOverlay`).
    void applyUnit(forms::FieldState& state, std::optional<std::string> const& unit,
                   std::vector<std::pair<forms::FieldState*, std::size_t>>& asLoaded) {
        detail::applyUnitOverlay(_unitApplied, state, unit, asLoaded);
    }

    template <typename Test>
    [[nodiscard]] std::size_t countCells(Test test) const {
        std::size_t count = 0;
        for (auto const& row : _rowsSource->array().rows()) {
            for (GridColumn const& column : _columns) {
                forms::FieldState const* const state = memberOf(column, *row);
                count += state != nullptr && test(*state) ? 1U : 0U;
            }
        }
        return count;
    }

    // The cells the spans cover and the spans each row gives, as of a snapshot of the rows, the layout, the sort and
    // the rows the view shows.
    struct Coverage {
        std::shared_ptr<table::RowSnapshot const> snapshot;
        std::vector<std::string> layout;
        bool sorted = false;
        std::vector<Key> order;
        std::unordered_map<Key, std::vector<std::string>> covered;
        std::unordered_map<Key, std::vector<CellSpan>> given;
    };

    // The coverage of the rows now, computed again once the rows, the layout, the sort or the rows shown changed.
    // NOLINTNEXTLINE(readability-function-cognitive-complexity): rows, their spans, and the cells each covers.
    [[nodiscard]] Coverage const& coverageNow() const;

    forms::FormSession* _form;
    std::weak_ptr<void const> _formAlive;
    std::string _arrayPath;
    std::vector<GridColumn> _columns;
    std::function<std::vector<CellSpan>(forms::RowState const&)> _spansOf;
    mutable std::optional<Coverage> _coverage;
    FormatContext _format;
    reactive::Signal<std::uint64_t> _formatVersion;
    // The unit the open editor's field was entered in when the editor opened.
    std::size_t _openedUnit = 0;
    // Whether that field differed then from what was loaded, and the form's load count then.
    bool _openedModified = false;
    std::uint64_t _openedLoads = 0;
    // Moves with each change of `_layout`, which a drawn span's columns follow.
    reactive::Signal<std::uint64_t> _layoutVersion;
    std::vector<std::string> _layout;
    std::shared_ptr<FormRowsSource> _rowsSource;
    std::unique_ptr<GridRows> _rows;
    std::function<void()> _committed;
    std::optional<std::size_t> _hook;
    // The unit each member's `unit` overlay last gave, by the member's path; a member it never reached has none.
    std::unordered_map<std::string, std::optional<std::string>> _unitApplied;
    std::uint64_t _unitGeneration = 0;  // the form's loads the units above were applied after
    std::unique_ptr<reactive::Effect> _overlays;
    // The rows the last removal took, and what the collection held right after it: an undo puts them back only while
    // it still holds that.
    std::vector<forms::RemovedRow> _removed;
    std::string _afterRemove;
    // The form's record count when they were removed.
    std::uint64_t _removedRecord = 0;
};

/// @brief One cell of a fixed grid's row: a field of the form it edits, an expression it shows, or a literal text.
///
/// A cell with `field` edits that field; a cell without one is read-only and shows `value`, else `text`.
struct FixedCell {
    /// @brief The path of the form field the cell edits (`limits.density.min`); in a block, relative to the block's
    ///        row, so `mass` is `specimens#<key>.mass`. Empty for a cell that shows `value` or `text`.
    std::string field;
    /// @brief What a `{value}` cell shows, read with the block's row, null outside a block. Tracked.
    std::function<std::string(forms::RowState const*)> value;
    /// @brief What a `{text}` cell shows.
    std::string text;
    /// @brief How many rows the cell covers, its own included, downwards.
    std::size_t rows = 1;
    /// @brief How many columns the cell covers, its own included, to the right in the layout.
    std::size_t columns = 1;
    /// @brief Whether the cell is read-only beyond its field (`CellFacts::overlayReadOnly`), read with the block's
    ///        row, null outside a block. Tracked.
    std::function<bool(forms::RowState const*)> readonly;
    /// @brief The entry places of the cell's field, which are also its wire `dp`, read with the block's row, null
    ///        outside a block; nothing keeps the field's. Tracked.
    std::function<std::optional<std::uint32_t>(forms::RowState const*)> decimals;
    /// @brief The unit the cell's field is entered in, an id of its `FieldSpec::units`, read with the block's row,
    ///        null outside a block; applied as a grid column's `unit` overlay is (`GridColumn::unit`). Tracked.
    std::function<std::optional<std::string>(forms::RowState const*)> unit;
    /// @brief The options the cell's field offers, as their values' JSON literals, narrowing a choice's, read with the
    ///        block's row, null outside a block; nothing offers every option. Tracked.
    std::function<std::optional<std::vector<std::string>>(forms::RowState const*)> options;
    /// @brief The cell's field's placeholder, read with the block's row, null outside a block; empty keeps the
    ///        field's. Tracked.
    std::function<std::string(forms::RowState const*)> placeholder;
};

/// @brief One row of a fixed grid: its key, its label and its cells by column id.
struct FixedRow {
    /// @brief The row's key, unique among the grid's parts.
    std::string key;
    /// @brief The row's name: what an assistive technology reads for it.
    std::string label;
    /// @brief The row's name while it follows something, such as the language; read in place of `label` when given.
    ///        Tracked.
    std::function<std::string()> labelNow;
    /// @brief The row's cells, by column id; a column with no cell here shows nothing and takes no edit.
    std::map<std::string, FixedCell, std::less<>> cells;
};

/// @brief Rows of a fixed grid repeated for each row of a form's `ObjectArray` field.
struct FixedBlock {
    /// @brief The path of the collection the rows repeat over.
    std::string forEach;
    /// @brief The rows repeated for each of its rows, in order; a cell's `field` is relative to that row.
    std::vector<FixedRow> rows;
};

/// @brief A fixed grid: rows a standard or a specification fixes, each cell its own field of a form, of its own kind,
///        places and editor.
///
/// Every row is held, so `keyAt` is never empty below `rowCount`. A fixed row's key is its `FixedRow::key`; a block
/// row's is the collection row's key and the part's joined, `"<row key>/<key>"`, so it stays the same while rows of
/// the collection are added and removed. The rows are in the parts' order, a block's in its collection's order, and
/// are never sorted, filtered or rearranged; the columns may be hidden and resized. Spans cover cells while the mount
/// realizes every row, as a grid of a form's do; once the rows are windowed the mount draws none and every cell is
/// shown. A cell with no field is read-only.
class MORPH_API FixedGridSource final : public GridSource {
public:
    /// @brief A part of a fixed grid: a row, or a block of rows.
    using Part = std::variant<FixedRow, FixedBlock>;

    /// @brief A fixed grid.
    /// @param runtime The runtime its state is tracked on, and whose owner its rows are delivered on. Borrowed.
    /// @param form    The form whose fields the cells edit; null for a grid of `value` and `text` cells only.
    ///                Borrowed: it must outlive the source.
    /// @param rows    The parts, in order.
    /// @param columns The columns, each id once: only their ids and labels are read.
    /// @param format  How values are shown.
    /// @throws std::invalid_argument when a key is empty, holds a `/` or is given twice, a cell names a field with
    ///         @p form null or a field the form does not have, or a block repeats over no collection of the form.
    FixedGridSource(reactive::Runtime& runtime, forms::FormSession* form, std::vector<Part> rows,
                    std::vector<GridColumn> columns, FormatContext format);

    FixedGridSource(FixedGridSource const&) = delete;
    FixedGridSource& operator=(FixedGridSource const&) = delete;
    FixedGridSource(FixedGridSource&&) = delete;
    FixedGridSource& operator=(FixedGridSource&&) = delete;

    /// @brief Stops watching the collections and removes the commit `onBeforeSubmit` registered.
    ~FixedGridSource() override;

    /// @brief The rows; the collections' rows are taken in first.
    /// @return The count.
    [[nodiscard]] std::size_t rowCount() const override;

    /// @brief The key at a position; the collections' rows are taken in first.
    /// @param viewRow The position.
    /// @return The key; empty past the rows.
    [[nodiscard]] std::optional<Key> keyAt(std::size_t viewRow) const override;

    /// @brief Where a key's row is; the collections' rows are taken in first.
    /// @param key The key.
    /// @return The position, or nothing.
    [[nodiscard]] std::optional<std::size_t> positionOf(Key const& key) const override;

    /// @brief Whether the view as last laid out has a key's row.
    /// @param key The key.
    /// @return True when it has.
    [[nodiscard]] bool showsRow(Key const& key) const override { return _index.contains(key); }

    /// @brief The visible columns in layout order.
    /// @return The ids, as `setLayout` gave them; every column in declared order before it.
    [[nodiscard]] std::vector<std::string> columns() const override { return _layout; }

    /// @brief Shows the cells in another formatting from now on: a mounted cell's text follows.
    /// @param format How values are shown.
    void setFormat(FormatContext format);

    /// @brief Sets the visible columns in layout order: what the walk follows, and what a span is cut over.
    /// @param visible The column ids.
    void setLayout(std::vector<std::string> visible);

    /// @brief A cell's field. Tracked through the collections' rows.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The field; null for a cell with none, an unknown row or column, or a block row's field its collection
    ///         row lacks.
    [[nodiscard]] forms::FieldState* field(Key const& key, std::string_view column) const;

    /// @brief A row's label.
    /// @param key The row's key.
    /// @return Its `FixedRow::labelNow`, or else its `label`; empty for an unknown row.
    [[nodiscard]] std::string label(Key const& key) const;

    /// @brief The forms control of the cell's field.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The editor; a muted text for a cell with no field.
    [[nodiscard]] Node editor(Key const& key, std::string_view column) override;

    /// @brief Whether the cell's field is a Boolean.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return `true` for a Boolean.
    [[nodiscard]] bool toggles(Key const& key, std::string_view column) const override;

    /// @brief What a character typed on the cell is, by its field's kind (`detail::typingOf`).
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return What it is.
    [[nodiscard]] Typing typing(Key const& key, std::string_view column) const override;

    /// @brief `cellReadOnly` over the cell's field and its `readonly` overlay. Tracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return `true` when read-only: always for a `value` or a `text` cell.
    [[nodiscard]] bool readOnly(Key const& key, std::string_view column) const override;

    /// @brief Whether a span of another cell covers a cell: the rows below the spanning cell's, up to its `rows`, and
    ///        the columns `cutColumns` gives it over the layout, only while the rows are not windowed (`windowingOf`
    ///        over the rows and the layout's columns), which is while the mount draws the spans. Untracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return `true` when covered; the spanning cell itself is not, and no cell is while the rows are windowed.
    [[nodiscard]] bool covered(Key const& key, std::string_view column) const override;

    /// @brief The spans a row's cells give, each cut over the layout.
    /// @param key The row's key.
    /// @return The spans.
    [[nodiscard]] std::vector<CellSpan> spans(Key const& key) const override;

    /// @brief Whether a cell spans more than itself.
    /// @return `true` when one does.
    [[nodiscard]] bool spanning() const override;

    /// @brief The cell's draft. Untracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The draft; empty for a cell with no field.
    [[nodiscard]] std::string draft(Key const& key, std::string_view column) const override;

    /// @brief The unit the cell's draft is entered in. Untracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The index into its field's units; 0 for a cell with no field or no units.
    [[nodiscard]] std::size_t draftUnit(Key const& key, std::string_view column) const override;

    /// @brief The cell's text: a `text` cell's text, a `value` cell's value, a field's draft while blank or not
    ///        encoding, else its value at the field's places. Tracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The text.
    [[nodiscard]] std::string text(Key const& key, std::string_view column) const override;

    /// @brief The cell's text for the clipboard (`detail::copiedText`). Tracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The text.
    [[nodiscard]] std::string copied(Key const& key, std::string_view column) const override;

    /// @brief Writes pasted text into the cell's field (`detail::pasteField`); does nothing for a cell with none.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @param text   The text.
    void pasted(Key const& key, std::string_view column, std::string text) override;

    /// @brief Why the cell's value is refused: its draft does not encode, or the last submission refused it. Tracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The forms error's message, else the refusal's; empty for none.
    [[nodiscard]] std::optional<std::string> error(Key const& key, std::string_view column) const override;

    /// @brief Writes a user's draft into the cell's field.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @param draft  The draft.
    void write(Key const& key, std::string_view column, std::string draft) override;

    /// @brief An edit is meant: the form's derived values follow (`forms::FormSession::noteCommit`).
    void committed() override;

    /// @brief A cell's editor opened: its field fetches its options from now on (`forms::FieldState::openOptions`).
    /// @param key    The row's key.
    /// @param column The column's id.
    void editorOpened(Key const& key, std::string_view column) override;

    /// @brief A cell's editor closed without a commit: its field goes back to the unit it was entered in when the
    ///        editor opened, then to the draft it had then, so a unit switched in the editor does not reread the
    ///        draft.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @param kept   The draft the cell had when its editor opened.
    void editorCancelled(Key const& key, std::string_view column, std::string kept) override;

    /// @brief Writes into one cell what another cell of its column holds: the draft, in the unit the first cell is
    ///        entered in, the target switched to that unit first.
    /// @param from   The row whose cell is copied.
    /// @param destination The row whose cell takes it.
    /// @param column The column's id.
    /// @return `true` when the cell's unit or draft changed.
    bool copyCell(Key const& from, Key const& destination, std::string_view column) override;

    /// @brief Whether the form's derived values are the last ones loaded before a failure. Tracked.
    /// @return `forms::FormSession::deriveFailing`; `false` with no form.
    [[nodiscard]] bool deriveFailed() const override { return _form != nullptr && _form->deriveFailing(); }

    /// @brief Makes one more round of the form's derived values (`forms::FormSession::recalculate`).
    void recalculate() override;

    /// @brief The cell's marks: read-only, modified and not encoding; a computed or derived field's cell muted while a
    ///        round of derived values is in flight, and stale from a failed round until a round succeeds. Tracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The marks.
    [[nodiscard]] CellMarks marks(Key const& key, std::string_view column) const override;

    /// @brief The key a fixed grid's record holds in `#key`.
    /// @param record The record.
    /// @return The key; empty for a record without one.
    [[nodiscard]] std::optional<Key> keyOf(Value const& record) const override;

    /// @brief Whether a field cell of the row is modified (`forms::FormSession::modified`). Tracked.
    /// @param key The row's key.
    /// @return `true` when one is.
    [[nodiscard]] bool rowModified(Key const& key) const override;

    /// @brief The rows: one per row, in order, with no sort and no filter.
    /// @return They.
    [[nodiscard]] EngineRows& view() override;

    /// @brief Restores the cell's loaded value.
    /// @param key    The row's key.
    /// @param column The column's id.
    void revertCell(Key const& key, std::string_view column) override;

    /// @brief Restores the loaded values of the row's field cells.
    /// @param key The row's key.
    void revertRow(Key const& key) override;

    /// @brief A form's cells are put back to what the form loaded.
    /// @return `true`.
    [[nodiscard]] bool reverts() const override { return true; }

    /// @brief Registers @p commit with the form's submit for the source's life, so the form's submit ends an open edit
    ///        first. Does nothing with no form.
    /// @param commit The commit.
    void onBeforeSubmit(std::function<void()> commit);

    /// @brief How many field cells are modified. Tracked.
    /// @return The count.
    [[nodiscard]] std::size_t modifiedCount() const {
        return countCells([this](forms::FieldState const& state) { return _form->modified(state.path()); });
    }

    /// @brief How many rows have a modified field cell. Tracked.
    /// @return The count.
    [[nodiscard]] std::size_t modifiedRows() const;

    /// @brief How many field cells do not encode, or were refused. Tracked.
    /// @return The count.
    [[nodiscard]] std::size_t errorCount() const;

private:
    // A row as shown: its key, its part, the collection row of a block's row, and its cells' fields by column id.
    struct Expanded {
        Key key;
        FixedRow const* row = nullptr;
        forms::RowState const* specimen = nullptr;
        std::map<std::string, forms::FieldState*, std::less<>> fields;
    };

    // The cells the spans cover and the spans each row gives, as of an expansion and a layout.
    struct Coverage {
        std::uint64_t expansion = 0;
        std::vector<std::string> layout;
        std::unordered_map<Key, std::vector<std::string>> covered;
        std::unordered_map<Key, std::vector<CellSpan>> given;
    };

    // Each block's collection rows, by key and identity: a change of either is a change of the block's rows.
    using BlockRows = std::vector<std::vector<std::pair<std::uint64_t, forms::RowState const*>>>;

    [[nodiscard]] static std::span<FixedRow const> rowsOf(Part const& part);

    // The field spec at a path below some fields' specs; null for none.
    [[nodiscard]] static forms::FieldSpec const* specAt(std::span<forms::FieldSpec const> fields,
                                                        std::string_view path);

    [[noreturn]] static void refuse(std::string why) {
        throw std::invalid_argument{"morph::ui::FixedGridSource: " + std::move(why)};
    }

    // Keys are given once and not empty, and every field a cell names is the form's.
    // NOLINTNEXTLINE(readability-function-cognitive-complexity): one refusal per rule of a part.
    void checkParts() const;

    // Each block's collection rows now. Tracked: a reader follows a change of a block's rows.
    [[nodiscard]] BlockRows blockRows() const;

    // The rows from the parts and the collections' rows now, given to the rows' source as one reset.
    // NOLINTNEXTLINE(readability-function-cognitive-complexity): rebuilds the rows from the parts and the collections in one pass, each part kind appending in the order the document lists them
    void expand() const;

    // Takes in the collections' rows when a block's changed, and the engine the reset at once.
    void sync() const;

    // A change of a block's rows is taken in at the next turn of the owner, so the mount hears it without a read.
    void watch();

    [[nodiscard]] Expanded const* expandedOf(Key const& key) const;

    // A cell's part and its block's collection row; null for no cell.
    [[nodiscard]] std::pair<FixedCell const*, forms::RowState const*> cellOf(Key const& key,
                                                                             std::string_view column) const;

    // Each field cell's overlays onto its field: its places, its entry unit, its options and its placeholder. Rerun
    // when a block's rows, an overlay's reads or the form's load count change. A load sets a field's unit afresh, so
    // the units the overlays gave an unmodified field before it are forgotten and given again as loaded. A switch as
    // loaded is no load and moves no load count, so no grid takes another grid's switch for a load, whatever units
    // they give.
    // NOLINTNEXTLINE(readability-function-cognitive-complexity): one section per overlay.
    void applyOverlays();

    template <typename Test>
    [[nodiscard]] std::size_t countCells(Test test) const {
        sync();
        std::size_t count = 0;
        for (Expanded const& row : _expanded) {
            for (auto const& [column, state] : row.fields) {
                count += state != nullptr && test(*state) ? 1U : 0U;
            }
        }
        return count;
    }

    // The coverage of the rows now, computed again once the rows or the layout changed.
    // NOLINTNEXTLINE(readability-function-cognitive-complexity): recomputes the coverage once from the rows and the layout; the span walk and the cache check share the running coverage
    [[nodiscard]] Coverage const& coverageNow() const;

    reactive::Runtime* _rt;
    forms::FormSession* _form;
    std::weak_ptr<void const> _formAlive;
    std::vector<Part> _parts;
    std::vector<GridColumn> _columns;
    FormatContext _format;
    reactive::Signal<std::uint64_t> _formatVersion;
    // The unit the open editor's field was entered in when the editor opened.
    std::size_t _openedUnit = 0;
    // Whether that field differed then from what was loaded, and the form's load count then.
    bool _openedModified = false;
    std::uint64_t _openedLoads = 0;
    // Moves with each change of `_layout`, which a drawn span's columns follow.
    reactive::Signal<std::uint64_t> _layoutVersion;
    std::vector<std::string> _layout;
    std::shared_ptr<table::VectorSource> _data;
    std::unique_ptr<EngineRows> _rows;
    // The rows as shown, their positions by key, the collections' rows they were expanded from, and a count that moves
    // with each expansion.
    mutable std::vector<Expanded> _expanded;
    mutable std::unordered_map<Key, std::size_t> _index;
    mutable BlockRows _blockRows;
    mutable std::uint64_t _expansion = 0;
    mutable std::optional<Coverage> _coverage;
    std::optional<std::size_t> _hook;
    // The unit each field's `unit` overlay last gave, by the field's path, and the form's load count it was given at.
    std::unordered_map<std::string, std::optional<std::string>> _unitApplied;
    std::uint64_t _unitGeneration = 0;
    bool _watching = false;
    bool _posted = false;
    async::CallbackScope _alive;
    std::unique_ptr<reactive::Effect> _watch;
    std::unique_ptr<reactive::Effect> _overlays;
};

/// @brief One column of a model's table as a grid edits it.
struct ModelColumn {
    /// @brief The column's id.
    std::string id;
    /// @brief The action that edits the column's cells; none leaves the column read-only.
    std::optional<table::EditInfo> edit;
    /// @brief The edit action's form, `forms::FormModel::fromSchema` over the action's input schema; null for a
    ///        column with no edit.
    std::shared_ptr<forms::FormModel const> model;
    /// @brief The field of `model` the column's cells are: `value` for a `CellEdit`, `values.<member>` for a
    ///        `RowEdit`; empty for a column with no edit.
    std::string path;
};

/// @brief When a model's table commits its edits.
enum class EditMode : std::uint8_t {
    Cell,  ///< Each committed cell is its own request.
    Row,   ///< A row's committed cells are collected while focus stays in the row, and sent as one request.
};

/// @brief What a model's table's cells are edited and shown with.
struct ModelGridContext {
    /// @brief The runtime the source's state and its edit sessions are tracked on. Borrowed.
    reactive::Runtime* runtime = nullptr;
    /// @brief Fetches a choice field's options.
    forms::ChoiceFetcher choices;
    /// @brief The edit sessions' locale and patterns.
    forms::FormSessionOptions session;
    /// @brief How a cell's value is shown.
    FormatContext format;
    /// @brief Whether the principal may run an action: an edit action it may not run leaves its column read-only.
    ///        Tracked.
    std::function<bool(std::string_view action)> may;
};

/// @brief The cells of a model's table as a grid edits them: rows the window holds, each editable column's cells the
///        field of its edit action, drafts and their errors held by `table::CellEdits` by row key and column.
///
/// The rows are the window's view: `keyAt` is empty for a row not fetched yet, which stops a walk there. `view()` is a
/// decorator over the rows that sets their one change slot itself: on each change it first ends the modified marks of
/// every row the change brought (`table::CellEdits::rowFetched`), then calls the handler the mount set on it. The
/// table's own edits are sent through the `CellEdits`' commit function, never as runs of the session, so they make no
/// row busy: a cell being saved is stale, and its row takes further edits, queued behind it.
class MORPH_API ModelGridSource final : public GridSource {
public:
    /// @brief What a grid holds of edits not sent yet, kept while the table is mounted again.
    struct Unsent {
        /// @brief The cells collected for each row's request.
        std::map<Key, std::vector<table::EditCell>> held;
        /// @brief The cells whose next commit sends them though their draft did not change.
        std::vector<CellRef> resend;
    };

    /// @brief A model's table as a grid.
    /// @param rows    The window's rows; the decorator `view()` owns their change slot from now on.
    /// @param edits   The table's drafts and commits. Borrowed: it must outlive the source.
    /// @param columns Every column the table shows, each with its id; an editable one with its form and field.
    /// @param mode    When a row's edits are sent.
    /// @param context What the cells are edited and shown with.
    ModelGridSource(std::shared_ptr<TableRows> rows, table::CellEdits& edits, std::vector<ModelColumn> columns,
                    EditMode mode, ModelGridContext context);

    ModelGridSource(ModelGridSource const&) = delete;
    ModelGridSource& operator=(ModelGridSource const&) = delete;
    ModelGridSource(ModelGridSource&&) = delete;
    ModelGridSource& operator=(ModelGridSource&&) = delete;
    /// @brief Leaves the rows' change slot and the edits' receiver to whatever set them last: a source mounted after
    ///        this one may hold them already, and what this one set is refused once it is gone.
    ~ModelGridSource() override = default;

    /// @brief The description the rows follow: its key names a record's key, its columns are shown and edited, and
    ///        the drafts of a column it no longer has are dropped (`table::CellEdits::keepColumns`).
    /// @param description The description.
    void setDescription(table::TableDescription const& description);

    /// @brief Sets the visible columns in layout order: what the walk follows.
    /// @param visible The column ids.
    void setLayout(std::vector<std::string> visible);

    /// @brief Shows the cells in another formatting from now on.
    /// @param format How values are shown.
    void setFormat(FormatContext format);

    /// @brief Tells every reader of the cells that something they depend on and cannot track changed: the rows' busy
    ///        and failed states.
    void touch() { bump(); }

    /// @brief Follows the session's language and formats: what an editor opens with is spelled as it is read back. A
    ///        cell with a draft keeps its text.
    /// @param format The session's formatting, kept while it is used.
    void setSessionFormat(std::shared_ptr<FormatContext const> format);

    /// @brief Rows a keyed fetch named and found none of: their drafts, errors and marks go
    ///        (`table::CellEdits::rowAbsent`).
    /// @param keys The rows' keys.
    void rowsAbsent(std::span<table::RowId const> keys);

    /// @brief Hands over what is not sent yet, for the source the table is mounted again with: the open editor's text
    ///        is held as its cell's draft first, and nothing is sent.
    /// @return The edits; this source keeps none.
    [[nodiscard]] Unsent takeUnsent();

    /// @brief Takes over what the source mounted before held; `setDescription` drops what it no longer shows.
    /// @param unsent The edits.
    void adopt(Unsent unsent);

    /// @brief The rows are another person's to read: every draft, mark, held cell and open editor goes, unsent.
    void forgetRows();

    /// @brief The rows are another instance's, read by the same person: all goes as `forgetRows` lets it
    ///        go, but the committed edits that wait behind an earlier one of their row are handed over.
    /// @return The commits to send to the instance they were made on, one row's in order.
    [[nodiscard]] std::vector<table::RowEditRequest> leaveRows();

    /// @brief A row's key changed: the rows, the drafts, the cells held for the row's request and the focus move
    ///        what they hold by it.
    /// @param from The row's old key.
    /// @param destination   The row's new key.
    void moveKey(Key const& from, Key const& destination);

    /// @brief A cell's draft while one is held, for a cell view that shows it in place of the row's value. Tracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The draft; nothing while none is held.
    [[nodiscard]] std::optional<std::string> heldDraft(Key const& key, std::string_view column) const;

    /// @brief A cell's held draft as its cell shows it: a `Measure` column's with its field's unit, since the column's
    ///        other cells name their own. Tracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The text; nothing while no draft is held.
    [[nodiscard]] std::optional<std::string> heldText(Key const& key, std::string_view column) const;

    /// @brief The view's rows, fetched or not.
    /// @return `TableRows::total().rows`. Tracked.
    [[nodiscard]] std::size_t rowCount() const override;

    /// @brief The key of the row at a view position. Tracked: it answers once the row arrives.
    /// @param viewRow The position.
    /// @return The key; empty while the row is not fetched.
    [[nodiscard]] std::optional<Key> keyAt(std::size_t viewRow) const override;

    /// @brief Where a key's row is in the view among the rows held. The index is read from the rows' held ranges, a
    ///        bounded window of a model's table, once per change of the rows.
    /// @param key The key.
    /// @return The position; empty when no held row has the key.
    [[nodiscard]] std::optional<std::size_t> positionOf(Key const& key) const override;

    /// @brief The visible columns in layout order.
    /// @return The ids.
    [[nodiscard]] std::vector<std::string> columns() const override { return _layout; }

    /// @brief The forms control of the cell's field, its session loaded with the cell's draft or the row's value.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The editor; a muted text for a column with no edit.
    [[nodiscard]] Node editor(Key const& key, std::string_view column) override;

    /// @brief Whether the cell's field is a Boolean.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return `true` for a Boolean.
    [[nodiscard]] bool toggles(Key const& key, std::string_view column) const override;

    /// @brief What a character typed on the cell is, by its field's kind (`detail::typingOf`).
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return What it is.
    [[nodiscard]] Typing typing(Key const& key, std::string_view column) const override;

    /// @brief `cellReadOnly` over the cell's field, whether the principal may run its edit action, its
    ///        `EditInfo::readonly` companion, the row's busy and locked states and whether the cell is loaded.
    ///        Tracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return `true` when read-only.
    [[nodiscard]] bool readOnly(Key const& key, std::string_view column) const override {
        return cellReadOnly(factsOf(key, column));
    }

    /// @brief No cell of a model's table is covered.
    /// @param key    Unused.
    /// @param column Unused.
    /// @return `false`.
    [[nodiscard]] bool covered(Key const& key, std::string_view column) const override;

    /// @brief The cell's draft: the open editor's text, else the draft held, else the row's value as its field shows
    ///        it for editing. Untracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The draft; empty for a column with no edit.
    [[nodiscard]] std::string draft(Key const& key, std::string_view column) const override;

    /// @brief The unit the cell's draft is entered in. Untracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The index into its field's units; 0 for a cell with no field or no units.
    [[nodiscard]] std::size_t draftUnit(Key const& key, std::string_view column) const override;

    /// @brief The cell's text: its draft while one is held, else the row's value as the column shows it. Tracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The text.
    [[nodiscard]] std::string text(Key const& key, std::string_view column) const override;

    /// @brief Why the cell's value is refused: its draft does not encode, or the edit action refused it. Tracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The message; empty for none.
    [[nodiscard]] std::optional<std::string> error(Key const& key, std::string_view column) const override;

    /// @brief Writes a user's draft into the cell: its field takes it, and the draft is held with the field's error.
    ///        A draft that is the row's own value again is no draft.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @param draft  The draft.
    void write(Key const& key, std::string_view column, std::string draft) override;

    /// @brief An edit is meant: each cell written since the last commit is held with its encoding and, when it
    ///        encodes and the cell takes edits, sent as its own request (`EditMode::Cell`) or kept for its row's
    ///        request (`EditMode::Row`).
    void committed() override;

    /// @brief A cell's editor opened: its session is loaded with the cell, and a choice fetches its options.
    /// @param key    The row's key.
    /// @param column The column's id.
    void editorOpened(Key const& key, std::string_view column) override;

    /// @brief A cell's editor closed without a commit: the cell's draft, error and place among the cells written
    ///        since the last commit are what they were before the editor's first write, so a cancelled editor leaves
    ///        no edit behind; its field shows @p kept again.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @param kept   The draft the cell had when its editor opened.
    void editorCancelled(Key const& key, std::string_view column, std::string kept) override;

    /// @brief A cell's editor closed with its draft unchanged: the cell is no longer the open one, so its text is
    ///        the row's again, formatted, and a refetched row shows through.
    /// @param key    The row's key.
    /// @param column The column's id.
    void editorClosed(Key const& key, std::string_view column) override;

    /// @brief The cell's marks: read-only, modified from its commit's success until its row's next fetch, refused,
    ///        and stale while its commit is out. Tracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The marks.
    [[nodiscard]] CellMarks marks(Key const& key, std::string_view column) const override;

    /// @brief The key a record holds in the description's key column.
    /// @param record The record.
    /// @return The key; empty for a record without one, or before a description.
    [[nodiscard]] std::optional<Key> keyOf(Value const& record) const override;

    /// @brief Whether some cell of the row is modified or holds a draft. Tracked.
    /// @param key The row's key.
    /// @return `true` when one does.
    [[nodiscard]] bool rowModified(Key const& key) const override;

    /// @brief The decorator over the rows the mount is handed.
    /// @return It.
    [[nodiscard]] TableRows& view() override { return *_view; }

    /// @brief Why typing on a read-only cell is refused: the cell is not loaded, the row is being saved, or the row
    ///        is locked, in that order.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The status line's text; nothing for any other read-only cell.
    [[nodiscard]] std::optional<std::string> refusal(Key const& key, std::string_view column) const override;

    /// @brief Focus moved: in `EditMode::Row` the cells held for every other row are sent, a request per row.
    /// @param key The row focus is on now; nothing when it is on none.
    void focusRow(std::optional<Key> const& key) override;

    /// @brief `Ctrl+Enter`: every row's held cells are sent.
    void commitHeld() override;

    /// @brief A model's table selects rows, not rectangles of cells: it takes no paste and no fill.
    /// @return `false`.
    [[nodiscard]] bool selectsCells() const override { return false; }

    /// @brief Keeps what moves the focus with a row's key.
    /// @param link The controller's side.
    void followFocusWith(FocusLink link) override { _focus = std::move(link); }

    /// @brief Keeps what brings focus back to the first refused cell of a row commit in `EditMode::Row`.
    /// @param refocus Focuses a cell while the table has focus.
    void refocusWith(std::function<void(CellRef const&)> refocus) override { _refocus = std::move(refocus); }

    /// @brief Whether a cell's draft was refused when its row's held cells were sent, so its next commit sends it.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return `true` until the cell is committed again.
    [[nodiscard]] bool resends(Key const& key, std::string_view column) const override;

    /// @brief A held cell's refusal when its row became read-only for no reason the cell can name.
    static constexpr std::string_view kReadOnlyText = "This cell is read-only";
    /// @brief The status line's refusal of typing on a cell not loaded yet.
    static constexpr std::string_view kUnloadedText = "This value is not loaded yet";
    /// @brief The status line's refusal of typing on a measure in a unit its field cannot hold.
    static constexpr std::string_view kForeignUnitText = "This value's unit cannot be edited here";
    /// @brief The status line's refusal of typing in a row another run is saving.
    static constexpr std::string_view kBusyText = "This row is being saved";

private:
    // An editable column's form: its session, the row it is loaded with, its field's text and unit for that row's
    // value, and the body they were read from.
    struct Session {
        std::unique_ptr<forms::FormSession> form;
        std::optional<Key> loadedFor;
        std::string base;
        std::string loadedBody;
        std::size_t baseUnit = 0;  // the unit `base` is in
    };

    // A held row: its view index and its record, valid until the rows' next change.
    struct Located {
        std::int64_t index = 0;
        // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members): a view of a record the source holds for the length of the call that returns it; copying the record would defeat the lookup
        Value const& record;
    };

    // The rows the mount reads: the window's, with their one change slot set here.
    class MORPH_API Rows final : public TableRows {
    public:
        explicit Rows(ModelGridSource& source) : _source{&source}, _inner{source._rows.get()} {
            _inner->onChange(source._alive.guard([this](table::ViewChange const& change) { changed(change); }));
        }

        Rows(Rows const&) = delete;
        Rows& operator=(Rows const&) = delete;
        Rows(Rows&&) = delete;
        Rows& operator=(Rows&&) = delete;
        ~Rows() override = default;

        [[nodiscard]] TableTotal total() const override { return _inner->total(); }
        [[nodiscard]] TableTotal mountedTotal() const override { return _inner->mountedTotal(); }
        [[nodiscard]] std::optional<TableRowRef> row(std::int64_t index) const override { return _inner->row(index); }
        [[nodiscard]] table::UnloadedLevels unloadedLevels(std::int64_t index) const override {
            return _inner->unloadedLevels(index);
        }
        void visible(std::int64_t first, std::int64_t count, std::span<std::string const> columns) override {
            _inner->visible(first, count, columns);
        }
        async::Completion<std::expected<std::vector<table::RowId>, table::TableError>> keysOf(
            std::int64_t first, std::int64_t count) override {
            return _inner->keysOf(first, count);
        }
        void locateRow(table::RowId key, ::core::async::StopToken stop,
                       std::function<void(RowLocation const&)> done) override {
            _inner->locateRow(std::move(key), std::move(stop), std::move(done));
        }
        async::Completion<std::expected<std::vector<FetchedRow>, table::TableError>> fetchRows(
            std::vector<table::RowId> keys, std::vector<std::string> columns) override {
            return _inner->fetchRows(std::move(keys), std::move(columns));
        }
        std::expected<void, table::TableError> setSort(SortChain sort) override {
            return _inner->setSort(std::move(sort));
        }
        std::expected<void, table::TableError> setFilter(table::FilterSpec filter) override {
            return _inner->setFilter(std::move(filter));
        }
        async::Completion<std::expected<table::DistinctValues, table::TableError>> distinctValues(
            table::DistinctRequest request) override {
            return _inner->distinctValues(std::move(request));
        }
        [[nodiscard]] TableCountsView counts() const override { return _inner->counts(); }
        [[nodiscard]] std::expected<ViewSelection, SelectAllRefusal> selectView() const override {
            return _inner->selectView();
        }
        [[nodiscard]] SelectedCount selectedCount(TableSelection const& selection) const override {
            return _inner->selectedCount(selection);
        }
        [[nodiscard]] bool leftView(table::RowId const& key) const override { return _inner->leftView(key); }
        [[nodiscard]] RetainResult retain(std::span<table::RowId const> keys) override { return _inner->retain(keys); }
        void clearRetained() override { _inner->clearRetained(); }
        [[nodiscard]] bool unmatched(table::RowId const& key) const override { return _inner->unmatched(key); }
        void holdRefetches(std::uint64_t run) override { _inner->holdRefetches(run); }
        void releaseRefetches(std::uint64_t run) override { _inner->releaseRefetches(run); }
        async::Completion<std::expected<std::vector<FetchedRow>, table::TableError>> rowsOf(
            std::int64_t first, std::int64_t count, std::span<std::string const> columns) override {
            return _inner->rowsOf(first, count, columns);
        }
        [[nodiscard]] RowStates& states() override { return _inner->states(); }
        [[nodiscard]] RowStates const& states() const override { return _inner->states(); }
        [[nodiscard]] std::vector<std::pair<std::int64_t, std::int64_t>> heldRanges() const override {
            return _inner->heldRanges();
        }
        void moveKey(table::RowId const& from, table::RowId const& target) override { _source->moveKey(from, target); }
        void onChange(std::function<void(table::ViewChange const&)> handler) override {
            _handler = std::move(handler);
        }

    private:
        // The rows a change brought are fetched: their modified marks end before anything reads the rows, then the
        // mount hears the change.
        void changed(table::ViewChange const& change);

        ModelGridSource* _source;
        TableRows* _inner;
        std::function<void(table::ViewChange const&)> _handler;
    };

    // The view indices, after the whole change, of the rows its `Inserted` and `Changed` operations brought.
    // NOLINTNEXTLINE(readability-function-cognitive-complexity): walks the change's operations once, shifting the collected indices as each insert or removal passes; the shift depends on the operation kind
    [[nodiscard]] static std::vector<std::size_t> broughtRows(table::ViewChange const& change);

    void bump() { _version.set(_version.peek() + 1); }

    [[nodiscard]] ModelColumn const* columnOf(std::string_view columnId) const;

    [[nodiscard]] table::TableColumn const* describedColumn(std::string_view columnId) const;

    [[nodiscard]] Session const* sessionOf(std::string_view column) const;

    [[nodiscard]] forms::FieldState* fieldOf(std::string_view column) const;

    // The held row with a key: its view index and record. Tracked through the source's version.
    [[nodiscard]] std::optional<Located> locate(Key const& key) const;

    // Every fact the cell's read-only state follows from. Tracked.
    [[nodiscard]] CellFacts factsOf(Key const& key, std::string_view column) const;

    // The column's session loaded with the cell: with the row's value, and then the draft held, unless it holds the
    // cell already. Null for a column with no edit.
    Session* loaded(Key const& key, std::string_view column);

    // The body a column's session is prefilled with for the row's present value.
    [[nodiscard]] std::string prefillBody(Key const& key, std::string_view column) const;

    // Holds the field's text as the cell's draft, with the field's error; the row's own value again is no draft.
    void hold(Key const& key, std::string_view column);
    void noteOpened(CellRef const& cell);

    // The cell's draft, held, and its cell of a request when it encodes and the cell takes edits. A cell that became
    // read-only while it was edited is not sent: an edit of a value the user has not seen, or of a row another run is
    // saving, would overwrite what arrives.
    std::optional<table::EditCell> encode(Key const& key, std::string const& column);

    // Sends a row's held cells as one request. A cell that became read-only since it was held (its row busy with
    // another run, locked, or not loaded) is not sent: it keeps its draft, as an edit refused at the cell does.
    void send(Key const& row);

    // A row commit settled: the cells follow, and in `EditMode::Row` a refusal brings focus back to the row's first
    // refused cell in layout order.
    void rowSettled(table::RowId const& row, bool refused);

    // A record's value as its field's wire form. A `Date` cell is `YYYY-MM-DD` text and a `DateTime` cell a timestamp,
    // which a `Date` or `DateTime` field reads as it is; an `EpochDate` field reads days and an `EpochDateTime` field
    // seconds, so those are counted from the epoch. A measure is an amount in its own unit and a `Quantity` field's
    // value an amount in its canonical unit: the amount is converted through the description's units, and one the
    // units cannot convert opens blank rather than as a figure in the wrong unit.
    [[nodiscard]] std::string wireOf(Value const& value, forms::FieldSpec const& spec) const;

    // A measure's amount in its `Quantity` field's canonical unit, through the description's units; nothing when they
    // cannot convert it (a unit they lack, another dimension), so the cell is read-only.
    [[nodiscard]] std::optional<math::Rational> inFieldUnit(Quantity const& measure,
                                                            forms::FieldSpec const& spec) const;

    // A record's value as a cell of its column.
    [[nodiscard]] static table::Cell cellOf(Value const* value);

    std::shared_ptr<TableRows> _rows;
    table::CellEdits* _edits;
    std::vector<ModelColumn> _columns;
    EditMode _mode;
    ModelGridContext _context;
    // Outlives the sessions below, which hold its translations.
    std::shared_ptr<FormatContext const> _sessionFormat;
    reactive::Runtime* _rt;
    reactive::Signal<std::uint64_t> _version;
    // The cell whose editor is open, or whose text was written last: its field holds its text.
    reactive::Signal<std::optional<CellRef>> _open;
    std::vector<std::string> _layout;
    std::optional<table::TableDescription> _description;
    std::map<std::string, Session, std::less<>> _sessions;
    // Cells written since the last commit, and the cells each row holds for its request in `EditMode::Row`.
    std::vector<CellRef> _dirty;
    // The cell an editor was last opened or written on, and what it held before: what a cancel puts back.
    struct Opened {
        CellRef cell;
        bool dirty = false;
        table::HeldDraft held;
        std::size_t unit = 0;        // the unit the field was entered in
        std::uint64_t landings = 0;  // `CellEdits::landing` of the cell then, its count
        bool written = false;        // whether its draft was written since
    };
    // Puts back what the cell held when its editor opened, as far as no answer of the server came meanwhile.
    void putBack(Opened opened);
    std::optional<Opened> _opened;
    std::map<Key, std::vector<table::EditCell>> _held;
    // A cell of a row commit under way, with the draft it was sent for.
    struct SentCell {
        table::EditCell cell;
        std::optional<std::string> draft;
    };
    // The row commits under way, first sent first, and the cells of refused ones no error named: they still hold what
    // was sent and nothing of it was saved, so the row's next commit sends them again.
    std::map<Key, std::vector<std::vector<SentCell>>> _sent;
    std::map<Key, std::vector<SentCell>> _again;
    std::function<void(CellRef const&)> _refocus;
    FocusLink _focus;
    // Cells refused when their row's held cells were sent, which their next commit sends.
    std::vector<CellRef> _resend;
    // The description's units, through which a measure is converted into its field's unit.
    std::shared_ptr<table::UnitRegistry const> _units;
    // The held rows' view indices by key, as of a count of the rows' changes: the cells' own changes do not move rows.
    std::uint64_t _rowsVersion = 0;
    mutable std::unordered_map<Key, std::size_t> _positions;
    mutable std::optional<std::uint64_t> _positionsVersion;
    async::CallbackScope _alive;
    std::unique_ptr<Rows> _view;
};

/// @brief A grid of a form, owned whole: the source, the controller, and the node that shows them.
struct FormGrid {
    /// @brief The grid's source.
    std::shared_ptr<FormGridSource> source;
    /// @brief The grid's controller.
    std::shared_ptr<GridController> grid;
    /// @brief The table node; it keeps the controller and the source alive.
    Node node;
};

/// @brief Builds a grid of a form's collection: the source, the controller over the form's runtime, whose commit of an
///        open editor the form's submit runs first, and the node over one table column per grid column.
/// @param form    The form. Borrowed: it must outlive the grid.
/// @param array   The collection field.
/// @param columns The grid's columns.
/// @param options The walk and the activation.
/// @param format  How values are shown.
/// @param table   The table's other options.
/// @param shown   The table's columns, one per grid column in its order, each with the grid column's id; empty: each
///                with the grid column's id and label alone.
/// @return The grid.
/// @throws std::invalid_argument when @p array is not a collection of @p form, a column names no member, or @p shown
///         is neither empty nor one per grid column.
[[nodiscard]] MORPH_API FormGrid makeFormGrid(forms::FormSession& form, forms::FieldState const& array,
                                              std::vector<GridColumn> columns, GridOptions options,
                                              FormatContext format, TableOptions table = {},
                                              std::vector<TableColumn> shown = {});

/// @brief The node of a grid of a form's collection (`makeFormGrid`), for a form's own view.
/// @param form    The form.
/// @param array   The collection field.
/// @param columns The grid's columns.
/// @param options The walk and the activation.
/// @param format  How values are shown.
/// @return The node; it keeps the grid alive.
[[nodiscard]] inline Node formGrid(forms::FormSession& form, forms::FieldState const& array,
                                   std::vector<GridColumn> columns, GridOptions options, FormatContext format) {
    return makeFormGrid(form, array, std::move(columns), std::move(options), std::move(format)).node;
}

}  // namespace morph::ui
