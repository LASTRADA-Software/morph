// SPDX-License-Identifier: Apache-2.0

#pragma once

/// @file ui/grid.hpp
/// @brief A grid: a table whose cells are edited. `GridController` holds a grid's focus, its cell editor and its walk
///        over a `GridSource`; `SummaryRows` interleaves a grid's summary rows with its data rows. The sources that
///        edit through a form, and `makeFormGrid`, are in `ui/grid_sources.hpp`.
///
/// The header does not include the forms engine: a translation unit that drives a grid through `GridSource` alone
/// does not parse it.
///
/// Specified in `docs/spec/table/editing.md`.

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <morph/export.hpp>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "mount.hpp"

namespace morph::forms {
class FieldState;
}  // namespace morph::forms

namespace morph::ui {

/// @brief Where `Enter` moves after it commits a cell's editor.
enum class EnterMoves : std::uint8_t {
    Down,   ///< To the first editable cell below, in the same column.
    Right,  ///< To the next editable cell of the row.
    None,   ///< Nowhere: focus stays on the cell.
};

/// @brief The order `Tab` walks a grid's editable cells in.
enum class Walk : std::uint8_t {
    Rows,     ///< Along a row, then the next row.
    Columns,  ///< Down a column, then the next column.
};

/// @brief How a grid walks and what activating a read-only cell does.
struct GridOptions {
    /// @brief Where `Enter` moves after a commit.
    EnterMoves enterMoves = EnterMoves::Down;
    /// @brief The order `Tab` follows.
    Walk walk = Walk::Rows;
    /// @brief The table's `onActivate`: what `Enter` or a double click on a read-only cell runs, with its row's key.
    std::function<void(Key)> onActivate;
    /// @brief Whether the walk past the end and `Enter` below the last row add a row, and an "Add row" button under
    ///        the grid does, up to the field's `maxItems`.
    bool appendRows = false;
    /// @brief Whether the rows are the record's: no row is inserted, deleted or appended, and no entry offers it.
    bool rowsFixed = false;
    /// @brief The most values one paste writes or drops: a larger block is refused whole, and nothing is written.
    std::size_t maxPasteCells = 10'000;
    /// @brief The most rows one copy puts on the clipboard (`GridController::copyRefusal`).
    std::size_t maxCopyRows = 10'000;
    /// @brief The timers the offer to undo a deletion ends on; without one it ends only at the grid's next change.
    reactive::Scheduler* scheduler = nullptr;
    /// @brief How long the offer to undo a deletion lasts, unless a change of the grid ends it first: a status line
    ///        notice's hold.
    std::chrono::milliseconds undoHold{6000};
};

/// @brief What a paste did with each value of its block.
struct PasteResult {
    /// @brief The values written into editable cells.
    std::size_t written = 0;
    /// @brief The values dropped on read-only or covered cells.
    std::size_t readOnly = 0;
    /// @brief The values dropped on rows past the last one that could not be added.
    std::size_t pastRows = 0;
    /// @brief The values dropped past the last visible column.
    std::size_t pastColumns = 0;
};

/// @brief The status line's notice after a paste.
/// @param result What the paste did.
/// @return `Pasted {written} values`, then, when anything was dropped, `; `, the parts present joined by ` and ` —
///         `{readOnly} on read-only cells`, `{pastRows} past the last row`, `{pastColumns} past the last column` —
///         and ` were dropped`.
[[nodiscard]] MORPH_API std::string pasteMessage(PasteResult const& result);

/// @brief Which row operations a grid offers now.
struct RowOps {
    /// @brief Whether a row can be inserted or appended.
    bool insert = false;
    /// @brief Whether a row can be deleted.
    bool remove = false;
    /// @brief Why one is not: the bound it would pass; empty when both are offered, or the rows are fixed.
    std::string why;
};

/// @brief Every fact a cell's read-only state follows from; `cellReadOnly` is the one rule over them.
struct CellFacts {
    /// @brief The cell's field; null for a column with no field (a display column), or a cell with none.
    forms::FieldState const* field = nullptr;
    /// @brief Whether the column has an edit: a form's member, or an edit action.
    bool hasEdit = true;
    /// @brief The column's `readonly` overlay, for the cell's row.
    bool overlayReadOnly = false;
    /// @brief The column's `EditInfo::readonly` companion, for the cell's row.
    bool companionReadOnly = false;
    /// @brief The row is busy with an action that is not the table's own edit.
    bool busy = false;
    /// @brief The row is locked by someone else.
    bool locked = false;
    /// @brief The cell's value is not loaded.
    bool unloaded = false;
    /// @brief The cell's value is in a unit its field cannot hold: a measure the table's units cannot convert into its
    ///        field's unit.
    bool foreignUnit = false;
};

/// @brief Whether a cell is read-only: what the walk skips, what refuses an edit, a paste and a fill, and what draws
///        on the read-only surface. Tracked through the field's `readonly()`.
/// @param facts The cell's facts.
/// @return `true` when the cell has no field or no edit, its field is read-only (`x-readonly`, `x-computed`,
///         `x-derived`, a `readonlyWhen` reaching it), or any other fact holds.
[[nodiscard]] MORPH_API bool cellReadOnly(CellFacts const& facts);

/// @brief What a grid's controller gives its source to keep the focus on its row's key. Where the focused row is in
///        the view, and the row that takes focus when it leaves, are the mount's, as for any table.
struct FocusLink {
    /// @brief A row's key changed from the first to the second: the focus and an open editor on it follow.
    std::function<void(Key const&, Key const&)> moved;
};

/// @brief What a grid edits: its rows by view index, which a model's table holds only a window of, and its cells by
///        row key and column id.
// NOLINTBEGIN(cppcoreguidelines-special-member-functions)
class MORPH_API GridSource {
public:
    GridSource() = default;
    GridSource(GridSource const&) = delete;
    GridSource& operator=(GridSource const&) = delete;
    virtual ~GridSource() = default;

    /// @brief The view's rows, fetched or not.
    /// @return The count.
    [[nodiscard]] virtual std::size_t rowCount() const = 0;

    /// @brief The key of the row at a view position.
    /// @param viewRow The position.
    /// @return The key; empty while that row is not fetched.
    [[nodiscard]] virtual std::optional<Key> keyAt(std::size_t viewRow) const = 0;

    /// @brief Where a key's row is in the view now.
    /// @param key The key.
    /// @return The view position; empty when the view has no row with the key.
    [[nodiscard]] virtual std::optional<std::size_t> positionOf(Key const& key) const = 0;

    /// @brief Whether the view has a key's row, as it was last laid out: unlike `positionOf` it takes nothing in, so a
    ///        computed value may ask it.
    /// @param key The key.
    /// @return True when the row is in the view.
    [[nodiscard]] virtual bool showsRow(Key const& key) const { return positionOf(key).has_value(); }

    /// @brief The ids of the visible columns in layout order: the walk's order. A cell is named by its column's id.
    /// @return The ids.
    [[nodiscard]] virtual std::vector<std::string> columns() const = 0;

    /// @brief The editor of an editable cell, built once per opening: the forms control of the cell's field. Never
    ///        asked of a read-only cell, or of one that `toggles`.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The editor.
    [[nodiscard]] virtual Node editor(Key const& key, std::string_view column) = 0;

    /// @brief What a character typed on a cell that is not being edited is.
    enum class Typing : std::uint8_t {
        Draft,    ///< The cell's new draft, which its editor opens with.
        Instant,  ///< The first character of a date, which its editor opens with as typed text; the value stays.
        Nothing,  ///< Only a reason to open the editor: a choice is picked in it, and the value stays.
    };

    /// @brief What a character typed on a cell becomes.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return What it is; the default takes it as the draft.
    [[nodiscard]] virtual Typing typing(Key const& key, std::string_view column) const {
        static_cast<void>(key);
        static_cast<void>(column);
        return Typing::Draft;
    }

    /// @brief Whether a cell's field is a Boolean, which `Space` flips and which opens no editor.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return `true` for a Boolean's cell.
    [[nodiscard]] virtual bool toggles(Key const& key, std::string_view column) const = 0;

    /// @brief Whether a cell is read-only (`cellReadOnly`). Tracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return `true` when read-only.
    [[nodiscard]] virtual bool readOnly(Key const& key, std::string_view column) const = 0;

    /// @brief Whether a cell is covered by a span.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return `true` when covered.
    [[nodiscard]] virtual bool covered(Key const& key, std::string_view column) const = 0;

    /// @brief The spans a row gives, for the mount to draw, while they apply (`covered` says when).
    /// @param key The row's key.
    /// @return Each span as `cutColumns` cuts it over the layout; none by default.
    [[nodiscard]] virtual std::vector<CellSpan> spans(Key const& key) const;

    /// @brief Whether any row may give spans: the mount then resolves them over every realized row.
    /// @return `false` by default.
    [[nodiscard]] virtual bool spanning() const { return false; }

    /// @brief A data row's cell content as a grid draws it, before its marks: its text, and its error as an accent.
    /// @param column The column's id.
    /// @param row    The signal holding the row's record; it must outlive the node.
    /// @return The cell's node.
    [[nodiscard]] Node cellContent(std::string const& column, reactive::Signal<Value> const& row);

    /// @brief A data row's cell as a grid draws it: `cellContent` with the cell's marks.
    /// @param column The column's id.
    /// @param row    The signal holding the row's record; it must outlive the node.
    /// @return The cell's node.
    [[nodiscard]] Node cellView(std::string const& column, reactive::Signal<Value> const& row);

    /// @brief A cell's draft, as the user typed it. Untracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The draft; empty for a cell with no field.
    [[nodiscard]] virtual std::string draft(Key const& key, std::string_view column) const = 0;

    /// @brief The unit a cell's draft is entered in: two drafts of one text in different units are different amounts.
    ///        Untracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The index into its field's units; 0 for a cell with no units.
    [[nodiscard]] virtual std::size_t draftUnit(Key const& key, std::string_view column) const;

    /// @brief A cell's display text. Tracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The text.
    [[nodiscard]] virtual std::string text(Key const& key, std::string_view column) const = 0;

    /// @brief The text a copy writes for a cell: one `pasted` reads back as the same value. The default is the
    ///        display text. Tracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The text.
    [[nodiscard]] virtual std::string copied(Key const& key, std::string_view column) const {
        return text(key, column);
    }

    /// @brief Writes pasted text into a cell. The default writes it as the draft.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @param text   The text.
    virtual void pasted(Key const& key, std::string_view column, std::string text) {
        write(key, column, std::move(text));
    }

    /// @brief Why a cell's value is refused. Tracked.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The message; empty for none.
    [[nodiscard]] virtual std::optional<std::string> error(Key const& key, std::string_view column) const = 0;

    /// @brief Writes a user's draft into a cell.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @param draft  The draft.
    virtual void write(Key const& key, std::string_view column, std::string draft) = 0;

    /// @brief An edit is meant: called once per change a user commits.
    virtual void committed() = 0;

    /// @brief A cell's marks. Tracked: every read it depends on is tracked, so a binding over it follows drafts,
    ///        errors, edits and row states.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The marks.
    [[nodiscard]] virtual CellMarks marks(Key const& key, std::string_view column) const = 0;

    /// @brief The key of the row a record is: a cell view knows its row only through the record its signal holds.
    /// @param record The record.
    /// @return The key; empty for a record with no key, which draws no marks.
    [[nodiscard]] virtual std::optional<Key> keyOf(Value const& record) const = 0;

    /// @brief Whether some cell of a row is modified, or the row was added since the load. Tracked.
    /// @param key The row's key.
    /// @return `true` when modified.
    [[nodiscard]] virtual bool rowModified(Key const& key) const = 0;

    /// @brief The data rows, by view index: what `rowCount`, `keyAt` and `positionOf` count.
    /// @return The rows.
    [[nodiscard]] virtual TableRows& view() = 0;

    /// @brief Restores a cell's loaded value. A source with no loaded values does nothing.
    /// @param key    The row's key.
    /// @param column The column's id.
    virtual void revertCell(Key const& key, std::string_view column);

    /// @brief Restores a row's loaded values. A source with no loaded values does nothing.
    /// @param key The row's key.
    virtual void revertRow(Key const& key) { static_cast<void>(key); }

    /// @brief Whether the source puts a cell back to what was loaded, so that the cell's menu offers it.
    /// @return `true` when `revertCell` and `revertRow` do something; `false` by default.
    [[nodiscard]] virtual bool reverts() const { return false; }

    /// @brief Holds the row an editor is open on where it is in the view, whatever its values do to the sort and the
    ///        filter; nothing lets it go. A source whose rows never move under an edit does nothing.
    /// @param key The row's key, or nothing.
    // NOLINTNEXTLINE(performance-unnecessary-value-param): `key` is moved into the source by its overriding implementation, which takes it by value; this default only discards it
    virtual void holdRow(std::optional<Key> key) { static_cast<void>(key); }

    /// @brief A cell's editor opened: a choice in it fetches its options from now on. A source with nothing to fetch
    ///        does nothing.
    /// @param key    The row's key.
    /// @param column The column's id.
    virtual void editorOpened(Key const& key, std::string_view column);

    /// @brief A cell's editor closed without a commit (Escape): the cell goes back to what it held when the editor
    ///        opened. The default writes the draft it had then.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @param kept   The draft the cell had when its editor opened.
    virtual void editorCancelled(Key const& key, std::string_view column, std::string kept) {
        write(key, column, std::move(kept));
    }

    /// @brief A cell's editor closed with its draft unchanged: neither a commit nor `editorCancelled` follows. A
    ///        source that holds the open cell apart lets it go. The default does nothing.
    /// @param key    The row's key.
    /// @param column The column's id.
    virtual void editorClosed(Key const& key, std::string_view column) {
        static_cast<void>(key);
        static_cast<void>(column);
    }

    /// @brief Writes into one cell what another cell of its column holds, as fill down does. The default writes the
    ///        draft when it differs; a source whose cells are entered in units of their own copies the amount, in the
    ///        unit the first cell is entered in, so equal text in another unit is not taken for an equal value.
    /// @param from   The row whose cell is copied.
    /// @param destination The row whose cell takes it.
    /// @param column The column's id.
    /// @return `true` when the cell took something it did not hold.
    virtual bool copyCell(Key const& from, Key const& destination, std::string_view column);

    /// @brief Whether the derived values are the last ones loaded before a failed round, until a round succeeds: what
    ///        the status line offers to recalculate. Tracked.
    /// @return `true` while it holds; `false` for a source with no derived values.
    [[nodiscard]] virtual bool deriveFailed() const { return false; }

    /// @brief Makes one more round of derived values. A source with none does nothing.
    virtual void recalculate() {}

    /// @brief Whether the grid's rows are its own to insert, delete and append: a source that is not offers no row
    ///        operation, as `GridOptions::rowsFixed` does.
    /// @return `false` unless a source says otherwise.
    [[nodiscard]] virtual bool rowsEditable() const { return false; }

    /// @brief How many rows the record holds, whatever the filter shows: what `bounds` is compared with. Tracked.
    /// @return The count; `rowCount` for a source whose view is its record.
    [[nodiscard]] virtual std::size_t heldRows() const { return rowCount(); }

    /// @brief The fewest and the most rows the record holds.
    /// @return `{minItems, maxItems}`; `{0, nothing}` for a source with no bound.
    [[nodiscard]] virtual std::pair<std::size_t, std::optional<std::size_t>> bounds() const {
        return {0, std::nullopt};
    }

    /// @brief Appends a blank row to the record. A source whose rows are not its own adds none.
    /// @return The new row's key; nothing when no row was added.
    virtual std::optional<Key> appendRow() { return std::nullopt; }

    /// @brief Inserts a blank row before the row at a view position. A source whose rows are not its own adds none.
    /// @param position The view position; `rowCount()` appends.
    /// @return The new row's key; nothing when no row was added.
    virtual std::optional<Key> insertRow(std::size_t position);

    /// @brief Inserts a blank row next to a row of the record: just before it, or just after it. The default
    ///        inserts by the row's view position, which is its place in the record while the view is neither sorted
    ///        nor filtered; a source whose view can be ordered apart from its record places the row by the record.
    /// @param row   The row's key.
    /// @param below `true` to insert after the row, `false` before it.
    /// @return The new row's key; nothing when no row was added.
    virtual std::optional<Key> insertBeside(Key const& row, bool below);

    /// @brief Removes rows from the record in one change, kept so `undoRemove` can put them back.
    /// @param keys The rows' keys.
    /// @return `true` when one of them held a value.
    virtual bool removeRows(std::span<Key const> keys);

    /// @brief Puts the rows the last `removeRows` took back, each where it stood, in one change, while the record has
    ///        not changed since; does nothing after a change.
    virtual void undoRemove() {}

    /// @brief Why typing on a read-only cell is refused, where the source can say more than that it is read-only.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return The status line's text; nothing for the plain refusal.
    [[nodiscard]] virtual std::optional<std::string> refusal(Key const& key, std::string_view column) const;

    /// @brief Focus moved: to a row, or onto no fetched row or out of the table. A source that holds a row's edits
    ///        back until focus leaves the row commits them here.
    /// @param key The row focus is on now; nothing when it is on none.
    virtual void focusRow(std::optional<Key> const& key) { static_cast<void>(key); }

    /// @brief `Ctrl+Enter`: commits what the source holds back. A source that holds nothing does nothing.
    virtual void commitHeld() {}

    /// @brief Whether a cell's draft was committed and refused before it was sent, so committing it again sends it
    ///        even though the user did not change it.
    /// @param key    The row's key.
    /// @param column The column's id.
    /// @return `false` unless a source holds such a draft.
    [[nodiscard]] virtual bool resends(Key const& key, std::string_view column) const;

    /// @brief Whether the grid selects rectangles of cells, and so takes a paste and a fill: a source whose rows are
    ///        selected as rows takes neither, and its `Shift`+arrows and `Ctrl+A` are the table's row selection.
    ///        `Delete` on the focused cell blanks it either way.
    /// @return `true` unless a source says otherwise.
    [[nodiscard]] virtual bool selectsCells() const { return true; }

    /// @brief Gives the source what follows the focused row's key when the key changes. A source whose keys never
    ///        change ignores it.
    /// @param link The controller's side; empty members when the controller goes.
    // NOLINTNEXTLINE(performance-unnecessary-value-param): `link` is moved into the source by its overriding implementation, which takes it by value; this default only discards it
    virtual void followFocusWith(FocusLink link) { static_cast<void>(link); }

    /// @brief Gives the source what moves focus to a cell while the table has focus: how a refusal that arrives after
    ///        focus left its row brings focus back. A source that never moves focus ignores it.
    /// @param refocus Focuses a cell while the table has focus; empty when the controller goes.
    // NOLINTNEXTLINE(performance-unnecessary-value-param): `refocus` is moved into the source by its overriding implementation, which takes it by value; this default only discards it
    virtual void refocusWith(std::function<void(CellRef const&)> refocus) { static_cast<void>(refocus); }
};
// NOLINTEND(cppcoreguidelines-special-member-functions)

/// @brief The record member naming a summary row's spec: its key. A data record never holds it.
inline constexpr std::string_view kSummaryField = "#summary";
/// @brief The record member holding the first data row a summary row's scope covers.
inline constexpr std::string_view kSummaryFirstField = "#first";
/// @brief The record member holding how many data rows a summary row's scope covers.
inline constexpr std::string_view kSummaryCountField = "#count";
/// @brief The record member holding a group summary's run ordinal; absent for a table's own summary.
inline constexpr std::string_view kSummaryRunField = "#run";
/// @brief The record member a summary row's record changes in whenever the data rows change, so its cells are
///        evaluated again.
inline constexpr std::string_view kSummaryVersionField = "#version";

/// @brief The records of view rows of the data rows, a summary row's `rows` scope.
/// @param rows  The data rows (a grid's `GridSource::view()`, or a `rows` table's rows), never a `SummaryRows`.
/// @param first The first view row.
/// @param count How many view rows.
/// @return The records, in view order; a row not fetched is left out. A grid row's record holds each member's encoded
///         value, `null` when blank or not encoding.
[[nodiscard]] MORPH_API ValueList summaryScopeRows(TableRows const& rows, std::int64_t first, std::int64_t count);

/// @brief A summary row a table or a group declares: its key, and whether it is drawn before the rows it summarises.
struct SummarySpec {
    /// @brief The summary's key, unique among the table's (or the group's) summaries.
    std::string key;
    /// @brief Whether it is drawn before the rows (`position: "top"`); after them otherwise.
    bool top = false;
};

/// @brief The rows a mount is handed for a table with summary rows: the data rows, with the table's summaries before
///        or after them and each run's after (or before) the run, and, once `setHeadings` is given, each run's
///        heading before it.
///
/// A forwarding decorator: it holds the data rows' one change slot and tells the mount each change in its own indices.
/// Summary and heading rows are outside the count, the selection, the sort and the filter: `total()` and `counts()`
/// are the data rows', `keysOf` skips them, and `mountedTotal()` is what the mount positions rows by. A summary row's
/// key is `"\x1Fsummary:" + key` (a group's `"\x1Fsummary:" + run ordinal + "/" + key`) and its record
/// `{"#summary": key, "#first": first data row, "#count": data rows in scope, "#version": n}`, a group's with
/// `"#run"` too; `#version` changes whenever the data rows change, so the summary's cells are evaluated again. A data
/// change the layout keeps is told as its own operations and a change of every summary and heading row.
class MORPH_API SummaryRows final : public TableRows {
public:
    /// @brief The runs of the data rows, each `{first, count}` in the data rows' view.
    using Runs = std::function<std::vector<std::pair<std::int64_t, std::int64_t>>()>;

    /// @brief Summary rows over data rows.
    /// @param data   The data rows. Must not be null.
    /// @param table  The table's own summaries, in order.
    /// @param perRun Each run's summaries, in order.
    /// @param runs   The runs of the data rows' view; empty or answering none for an ungrouped table.
    /// @throws std::invalid_argument when @p data is null.
    SummaryRows(std::shared_ptr<TableRows> data, std::vector<SummarySpec> table, std::vector<SummarySpec> perRun,
                Runs runs);

    SummaryRows(SummaryRows const&) = delete;
    SummaryRows& operator=(SummaryRows const&) = delete;
    SummaryRows(SummaryRows&&) = delete;
    SummaryRows& operator=(SummaryRows&&) = delete;

    /// @brief Gives the data rows' change slot up.
    ~SummaryRows() override { _data->onChange({}); }

    /// @brief Draws a heading row before each run, from now on.
    /// @param heading A run's heading row by its index among the runs: its key and record; empty draws none.
    void setHeadings(std::function<RowRecord(std::size_t run)> heading);

    /// @brief Takes the runs and the data rows in again, as a change of the data rows would, and tells the mount.
    void relayout();

    /// @brief The data rows.
    /// @return They.
    [[nodiscard]] TableRows& data() const noexcept { return *_data; }

    /// @brief The data rows' total: a summary row is outside the count.
    /// @return It.
    [[nodiscard]] TableTotal total() const override { return _data->total(); }

    /// @brief Every row the mount realizes: data, summary and heading rows.
    /// @return The total.
    [[nodiscard]] TableTotal mountedTotal() const override;

    /// @brief The row at a mounted index.
    /// @param index The index.
    /// @return A data row as the data rows give it, a summary or heading row as built; nothing past the rows.
    [[nodiscard]] std::optional<TableRowRef> row(std::int64_t index) const override;

    /// @brief The mounted index of a data row.
    /// @param dataRow The data row's view index.
    /// @return Its mounted index; nothing past the data rows.
    [[nodiscard]] std::optional<std::int64_t> mounted(std::int64_t dataRow) const;

    /// @brief The data row at a mounted index, or the nearest one to a summary or heading row (the one above on a
    ///        tie).
    /// @param mountedRow The mounted index.
    /// @return The data row's view index; nothing with no data row or past the rows.
    [[nodiscard]] std::optional<std::int64_t> data(std::int64_t mountedRow) const;

    /// @brief Whether a mounted row is a summary row.
    /// @param mountedRow The mounted index.
    /// @return `true` for a summary row.
    [[nodiscard]] bool summary(std::int64_t mountedRow) const;

    /// @brief The data rows' levels of a data row; nothing for a summary or heading row.
    /// @param index The mounted index.
    /// @return The levels.
    [[nodiscard]] table::UnloadedLevels unloadedLevels(std::int64_t index) const override;

    /// @brief Tells the data rows the data rows of a mounted range.
    /// @param first   The first mounted row.
    /// @param count   The rows.
    /// @param columns The columns.
    void visible(std::int64_t first, std::int64_t count, std::span<std::string const> columns) override;

    /// @brief The keys of the data rows of a mounted range: summary and heading rows are outside the selection.
    /// @param first The first mounted row.
    /// @param count The rows.
    /// @return The data rows' answer.
    async::Completion<std::expected<std::vector<table::RowId>, table::TableError>> keysOf(std::int64_t first,
                                                                                          std::int64_t count) override;

    /// @brief Finds a key's mounted index.
    /// @param key  The key.
    /// @param stop Once a stop is requested, @p done is not called.
    /// @param done Called with the mounted index, or nothing.
    void locateRow(table::RowId key, ::core::async::StopToken stop,
                   std::function<void(RowLocation const&)> done) override;

    /// @brief Rows by key, from the data rows.
    /// @param keys    The keys.
    /// @param columns The columns.
    /// @return The data rows' answer.
    async::Completion<std::expected<std::vector<FetchedRow>, table::TableError>> fetchRows(
        std::vector<table::RowId> keys, std::vector<std::string> columns) override {
        return _data->fetchRows(std::move(keys), std::move(columns));
    }

    /// @brief Sorts the data rows.
    /// @param sort The keys.
    /// @return The data rows' answer.
    std::expected<void, table::TableError> setSort(SortChain sort) override { return _data->setSort(std::move(sort)); }

    /// @brief Filters the data rows.
    /// @param filter The filter.
    /// @return The data rows' answer.
    std::expected<void, table::TableError> setFilter(table::FilterSpec filter) override {
        return _data->setFilter(std::move(filter));
    }

    /// @brief A column's distinct values, from the data rows.
    /// @param request The request.
    /// @return The data rows' answer.
    async::Completion<std::expected<table::DistinctValues, table::TableError>> distinctValues(
        table::DistinctRequest request) override {
        return _data->distinctValues(std::move(request));
    }

    /// @brief The data rows' counts.
    /// @return They.
    [[nodiscard]] TableCountsView counts() const override { return _data->counts(); }

    /// @brief The data rows' view as a selection takes it.
    /// @return Their answer.
    [[nodiscard]] std::expected<ViewSelection, SelectAllRefusal> selectView() const override {
        return _data->selectView();
    }

    /// @brief The data rows' count of a selection.
    /// @param selection The selection.
    /// @return Their answer.
    [[nodiscard]] SelectedCount selectedCount(TableSelection const& selection) const override {
        return _data->selectedCount(selection);
    }

    /// @brief Whether the data rows' view left a key.
    /// @param key The key.
    /// @return Their answer.
    [[nodiscard]] bool leftView(table::RowId const& key) const override { return _data->leftView(key); }

    /// @brief Retains data rows.
    /// @param keys The keys.
    /// @return Their answer.
    [[nodiscard]] RetainResult retain(std::span<table::RowId const> keys) override { return _data->retain(keys); }

    /// @brief Drops the data rows' retained rows.
    void clearRetained() override { _data->clearRetained(); }

    /// @brief Whether a data row is retained and unmatched.
    /// @param key The key.
    /// @return Their answer.
    [[nodiscard]] bool unmatched(table::RowId const& key) const override { return _data->unmatched(key); }

    /// @brief Holds the data rows' refetches.
    /// @param run The run.
    void holdRefetches(std::uint64_t run) override { _data->holdRefetches(run); }

    /// @brief Releases the data rows' refetches.
    /// @param run The run.
    void releaseRefetches(std::uint64_t run) override { _data->releaseRefetches(run); }

    /// @brief The data rows of a mounted range, with their cells.
    /// @param first   The first mounted row.
    /// @param count   The rows.
    /// @param columns The columns.
    /// @return The data rows' answer, in their view's indices.
    async::Completion<std::expected<std::vector<FetchedRow>, table::TableError>> rowsOf(
        std::int64_t first, std::int64_t count, std::span<std::string const> columns) override;

    /// @brief The data rows' states.
    /// @return They.
    [[nodiscard]] RowStates& states() override { return _data->states(); }

    /// @brief The data rows' states.
    /// @return They.
    [[nodiscard]] RowStates const& states() const override { return _data->states(); }

    /// @brief Moves a data row's key.
    /// @param from The old key.
    /// @param target   The new key.
    void moveKey(table::RowId const& from, table::RowId const& target) override { _data->moveKey(from, target); }

    /// @brief Sets the one receiver of the changes, in mounted indices.
    /// @param handler The receiver; empty to stop receiving.
    void onChange(std::function<void(table::ViewChange const&)> handler) override { _onChange = std::move(handler); }

private:
    struct Entry {
        enum class Kind : std::uint8_t { Data, Summary, Heading } kind = Kind::Data;
        std::int64_t data = 0;
        bool perRun = false;
        Key key;
        Value record;
    };

    [[nodiscard]] static std::shared_ptr<TableRows> checked(std::shared_ptr<TableRows> data);

    // The data row exactly at a mounted index; nothing for a summary or heading row.
    [[nodiscard]] std::optional<std::int64_t> exact(std::int64_t index) const;

    // The data rows of a mounted range: contiguous in the data rows' view, since summary and heading rows only
    // interleave them. A range of summary rows alone is the empty range at the data row it stands before.
    [[nodiscard]] std::pair<std::int64_t, std::int64_t> dataRange(std::int64_t first, std::int64_t count) const;

    // A summary row of @p spec over the data rows [first, first + count).
    [[nodiscard]] Entry summaryEntry(SummarySpec const& spec, std::optional<std::size_t> run, std::int64_t first,
                                     std::int64_t count) const;

    // The mounted rows, from the data rows' count and runs now.
    void rebuild();

    // Whether the rows hold a row per run: a heading or a group's summary.
    [[nodiscard]] static bool perRun(std::vector<Entry> const& entries) {
        return std::ranges::any_of(entries, &Entry::perRun);
    }

    // The data rows changed: the layout follows, and the mount hears the change in mounted indices, with every summary
    // row changed after it. A change whose rows a run's rows move among is a reset.
    void heard(table::ViewChange const& change);

    std::shared_ptr<TableRows> _data;
    std::vector<SummarySpec> _table;
    std::vector<SummarySpec> _perRun;
    Runs _runs;
    std::function<RowRecord(std::size_t run)> _heading;
    std::function<void(table::ViewChange const&)> _onChange;
    std::vector<Entry> _entries;
    std::vector<std::int64_t> _mounted;
    std::uint64_t _version = 0;
};

/// @brief A grid's focus, its cell editor and its walk over a `GridSource`, and the table node that shows them.
///
/// The editor's text is the cell's draft, live: an opening keeps the draft the cell held, a commit closes the editor
/// and calls `GridSource::committed` once when the draft changed, and `Escape` writes the kept draft back. A paste, a
/// fill, a clear and each row operation is one change too: it calls `GridSource::committed` once, however many cells
/// or rows it touches.
class MORPH_API GridController : public std::enable_shared_from_this<GridController> {
public:
    /// @brief A controller over a source.
    /// @param runtime The runtime its state is tracked on. Borrowed.
    /// @param source  The source. Borrowed: it must outlive the controller.
    /// @param options The walk and the activation.
    GridController(reactive::Runtime& runtime, GridSource& source, GridOptions options);

    GridController(GridController const&) = delete;
    GridController& operator=(GridController const&) = delete;
    GridController(GridController&&) = delete;
    GridController& operator=(GridController&&) = delete;
    /// @brief Takes back what the source was given to move focus with.
    ~GridController();

    /// @brief The focused cell. Tracked.
    /// @return The cell when its row is fetched; empty when nothing has focus or focus stands on a placeholder.
    [[nodiscard]] std::optional<CellRef> focus() const;

    /// @brief The focus as the mount shows it, what `Table::gridFocus` binds. Tracked.
    /// @return `{key, view position, column}` for a focused cell, `{none, view row, column}` while the walk stopped at
    ///         a row not fetched yet, which takes its key once the source answers for it.
    [[nodiscard]] std::optional<GridFocus> place() const;

    /// @brief Takes the cell a click or a key resolved to: `focusCell` for a fetched row, else the placeholder focus.
    /// @param target The cell.
    void focusPlace(GridFocus target);

    /// @brief Focuses a cell, as a click or an arrow does; a covered cell, and a key the view does not hold, are
    ///        refused. An open editor on another cell is committed first. The status line shows the cell's error while
    ///        it has focus. A cell outside the cell selection ends it.
    /// @param cell The cell.
    void focusCell(CellRef cell);

    /// @brief What `Enter` and `F2` with no editor, and a double click, do: focuses the cell, then opens its editor
    ///        holding the value on an editable cell (none for a Boolean), or runs `GridOptions::onActivate` on a
    ///        read-only one.
    /// @param cell The cell.
    void activate(CellRef cell);

    /// @brief The cell whose editor is open. Tracked.
    /// @return The cell, or none.
    [[nodiscard]] std::optional<CellRef> editing() const { return _editing.get(); }

    /// @brief The chords the table declares, what `Table::keyChords` binds. Tracked.
    /// @return With an editor open exactly `Enter`, `Tab`, `Shift+Tab`, `Escape` and `Ctrl+Enter`, so every other key
    ///         reaches the editor; with none, also `F2`, `Space`, `Delete`, `Shift` with an arrow, `Ctrl+A`, `Ctrl+V`,
    ///         `Ctrl+D`, `Ctrl+Shift+=` and `Ctrl+-`. `Ctrl+C` is the table's own copy key, which copies `copy()`.
    [[nodiscard]] std::vector<std::string> keyChords() const;

    /// @brief A chord pressed while the table has focus.
    /// @param chord The chord.
    /// @return `FocusNext` or `FocusPrevious` when `Tab` or `Shift+Tab` runs past the last or the first editable cell,
    ///         `Ignored` for a chord the grid does not take, else `Handled`.
    // NOLINTNEXTLINE(readability-function-cognitive-complexity): dispatches one chord across the focus, editing, selection and clipboard states; each branch checks the state the one before left
    KeyOutcome press(std::string_view chord);

    /// @brief Printable text: with an editor open, the editor's whole new text, as its input writes it; on a focused
    ///        cell with none, the cell's draft is kept, @p text written as the draft and the editor opened. A
    ///        read-only cell refuses it in the status line.
    /// @param text The text.
    void type(std::string_view text);

    /// @brief Focus left the table: an open editor is committed, and the source hears that focus is on no row.
    void leave();

    /// @brief The latest transient refusal or notice, else the focused cell's error while it has one. Tracked.
    /// @return The text; empty for none.
    [[nodiscard]] std::string message() const;

    /// @brief How many refusals and notices were given: it moves on each, so one equal to the last is posted again.
    ///        Tracked.
    /// @return The count.
    [[nodiscard]] std::uint64_t notices() const { return _notices.get(); }

    /// @brief A click on a cell: focuses it, and flips a Boolean's.
    /// @param cell The cell.
    void click(CellRef const& cell);

    /// @brief The choices the latest notice offers. Tracked.
    /// @return The entries.
    [[nodiscard]] std::vector<StatusEntry> const& messageEntries() const { return _messageEntries.get(); }

    /// @brief A state that lasts while its source holds: `kDeriveFailedText` from a failed round of derived values
    ///        until a round succeeds, a retry in flight included. Tracked.
    /// @return The text; empty for none.
    [[nodiscard]] std::string standing() const;

    /// @brief The choices the standing state offers: "Recalculate" (`recalculate`) while a round of derived values
    ///        failed. Tracked.
    /// @return The entries.
    [[nodiscard]] std::vector<StatusEntry> standingEntries() const;

    /// @brief An entry chosen in the status line: `recalculate` makes one more round of derived values, `undo` puts
    ///        back the rows the last deletion removed (`undo`).
    /// @param entryId The entry's id; one the grid does not offer is ignored.
    void chooseEntry(std::string_view entryId);

    /// @brief The grid's entries of a cell's menu: "Revert cell", enabled while the cell is modified, and "Revert
    ///        row", enabled while the row is modified, each restoring the loaded value and then committing once; then,
    ///        unless the rows are fixed, a separator and the row entries (`rowEntries`).
    /// @param row    The row's key.
    /// @param column The column's id.
    /// @return The entries.
    [[nodiscard]] std::vector<MenuItem> cellEntries(Key const& row, std::string_view column);

    /// @brief The row entries of a row's menus: "Insert row above", "Insert row below" and "Delete row", or "Delete
    ///        rows" when the cell selection spans more than one row and @p row is among them, deleting every row it
    ///        spans. An insertion is disabled at `maxItems` and a deletion where it would leave fewer than `minItems`,
    ///        each with the bound as its description. Each is one change.
    /// @param row The row's key.
    /// @return The entries; none while the rows are fixed.
    [[nodiscard]] std::vector<MenuItem> rowEntries(Key const& row);

    /// @brief The cell selection. Tracked.
    /// @return The range by its corners; none while no cell range is selected.
    [[nodiscard]] std::optional<CellRange> selection() const;

    /// @brief Copies the summary rows a rectangle spans with the data rows (`copy`): the rows the grid is mounted
    ///        over, and a summary cell's text.
    /// @param rows The summary rows over this grid's rows; null copies data rows only.
    /// @param text A summary row's cell text, by its record and its column's id.
    void copySummaries(std::shared_ptr<SummaryRows> rows,
                       std::function<std::string(Value const& record, std::string const& column)> text);

    /// @brief Selects a range of cells, or none; focus stays where it is.
    /// @param range The range by its corners, or nothing.
    void select(std::optional<CellRange> range) { setSelection(std::move(range)); }

    /// @brief The cells of the selection, else the focused cell, as clipboard text.
    /// @return Each cell's display text, tab-separated, a line per row in view order and the columns in layout order;
    ///         a tab or a line break inside a cell written as a space, and each line ended by a line break, so that a
    ///         blank last row is a row when pasted. Empty when no cell is selected or focused.
    /// @param labelOf Gives a column's label for a first line of labels; null copies the cells alone.
    // NOLINTNEXTLINE(readability-function-cognitive-complexity): builds the clipboard text for the selection or the focus in one walk over the rows and the columns in layout order
    [[nodiscard]] std::string copy(std::function<std::string(std::string const& column)> const& labelOf = {}) const;

    /// @brief Closes the editor of a row that is gone, whose text nothing can take.
    /// @param keys The keys of the rows gone.
    void rowsGone(std::span<table::RowId const> keys);

    /// @brief What was typed as the open editor opened, for its first text; it is handed out once.
    /// @return The text; empty when nothing waits.
    [[nodiscard]] std::string takeTyped() { return std::exchange(_typed, std::string{}); }

    /// @brief Why a copy of the selection, else of the focused cell, is refused: it spans more than
    ///        `GridOptions::maxCopyRows` rows.
    /// @param separator The grouping separator the bound is written with.
    /// @return `A copy holds at most {maxCopyRows} rows`; nothing when the copy may go ahead.
    [[nodiscard]] std::optional<std::string> copyRefusal(std::string_view separator = ",") const;

    /// @brief Writes tab-separated text into the grid from the focused cell right and down, the block keeping its
    ///        shape, as one change; the status line says how many values were written and dropped.
    ///
    /// Lines split on a line feed, a trailing carriage return removed from each and a final empty line dropped; values
    /// split on tabs, each trimmed of spaces. With no focus the block starts at the first row and the first visible
    /// column, in a grid with no rows at the first row the paste adds. A line past the last row appends a row while
    /// `appendRows` allows and the record holds fewer than `maxItems`, else each of its values is dropped. A value
    /// past the last visible column, or on a read-only or covered cell, is dropped. Every other value is written as
    /// the cell's draft (`GridSource::write`), all in one batch, then `GridSource::committed` is called once. A block
    /// of more than `GridOptions::maxPasteCells` values is refused whole, and nothing is written.
    /// @param text The text.
    /// @return What the paste did with each value.
    // NOLINTNEXTLINE(readability-function-cognitive-complexity): parses the block, writes each value and counts the written and the dropped in one pass; both tallies depend on each cell's outcome
    PasteResult paste(std::string_view text);

    /// @brief Copies the first row of the selection, else of the focused cell, into its other rows, editable cells
    ///        only, as one change.
    void fillDown();

    /// @brief Blanks the editable cells of the selection, else the focused cell, as one change.
    void clear();

    /// @brief Inserts a blank row above or below the focused row, as one change; focus stays where it is.
    /// @param below Whether the row goes below the focused one.
    void insertRow(bool below);

    /// @brief Deletes the rows the cell selection spans, else the focused row, as one change, at once. When one of
    ///        them held a value the status line says `Deleted {n} rows` (`Deleted 1 row`) with the entry "Undo"
    ///        (`undo`).
    void deleteRows();

    /// @brief Puts back the rows the last deletion removed, each where it stood, as one change, while the offer to
    ///        undo it stands: until the grid's next change, or `GridOptions::undoHold` after the deletion, whichever
    ///        comes first. Once the offer ends it does nothing, and so it does while the grid's rows cannot be edited.
    void undo();

    /// @brief Which row operations the grid offers now. Tracked.
    /// @return Insert and delete of one row, with the bound that stops one; neither while the rows are fixed.
    [[nodiscard]] RowOps rowOps() const;

    /// @brief Appends a row and focuses its first editable cell, as one change: what "Add row" under the grid does.
    void addRow();

    /// @brief Calls @p observer with the cell selection after each change of it, whatever made it.
    /// @param observer The observer; empty for none.
    void onSelectionChange(std::function<void(std::optional<CellRange> const&)> observer) {
        _selectionObserver = std::move(observer);
    }

    /// @brief Gives the grid the clipboard `Ctrl+V` reads.
    /// @param read Reads the clipboard's text; nothing when it holds none.
    void useClipboard(std::function<std::optional<std::string>()> read) { _readClipboard = std::move(read); }

    /// @brief Keeps something alive as long as the controller: what a node it built owns through it.
    /// @param kept The thing.
    void keepAlive(std::shared_ptr<void const> kept) { _kept_alive = std::move(kept); }

    /// @brief The table node over @p columns, wired to this controller: its focus, keys, text, clicks, focus leaving,
    ///        editor and cell menu. A node built while the controller is owned by a `shared_ptr` keeps it alive.
    /// @param columns Every column, hidden ones included, each with its id.
    /// @param options The table's other options. Its status is the grid's own messages unless it binds one; its
    ///        `cellMenu`'s entries are followed by the grid's, before its first separator.
    /// @param base    A model's table's source, whose rows and cells the grid marks; none for the grid's own rows.
    /// @return The node.
    // NOLINTNEXTLINE(readability-function-cognitive-complexity): one wire per seam of the table.
    [[nodiscard]] Node node(std::vector<TableColumn> columns, TableOptions options,
                            std::optional<TableSource> base = std::nullopt);

    /// @brief The status line's refusal of typing on a read-only cell.
    static constexpr std::string_view kReadOnlyText = "This cell is read-only";
    /// @brief The standing state while a round of derived values failed.
    static constexpr std::string_view kDeriveFailedText = "Derived values could not be recalculated";

private:
    // The cells a selection, else the focused cell, covers: keys in view order, column ids in layout order.
    struct Block {
        std::vector<Key> keys;
        std::vector<std::string> columns;
    };

    // The selection's rectangle, else the focused cell; nothing when a corner's row is not in the view or its column
    // is not visible. Untracked reads of the source.
    [[nodiscard]] std::optional<Block> block() const;

    // Whether a cell lies in the selection's rectangle.
    [[nodiscard]] bool inBlock(CellRef const& cell) const;

    // The rows the selection spans, in view order; none without a selection.
    [[nodiscard]] std::vector<Key> selectedRows() const;

    // Shift with an arrow: the selection's focus corner moves by a row or a column from where it is, its anchor the
    // focused cell when nothing was selected.
    void extend(int rows, int columns);

    // Ctrl+A: every cell of the view.
    void selectAll();

    // A paste's lines and values: lines split on LF, a trailing CR removed from each, a final empty line dropped;
    // values split on tabs and trimmed of spaces.
    [[nodiscard]] static std::vector<std::vector<std::string>> pasteLines(std::string_view text);

    // Why no row can be inserted: the record holds `maxItems`. Empty when one can. Tracked.
    [[nodiscard]] std::string insertRefusal() const;

    // Why @p count rows cannot be deleted: fewer than `minItems` would be left. Empty when they can. Tracked.
    [[nodiscard]] std::string removeRefusal(std::size_t count) const;

    // Inserts a blank row above or below a row, as one change.
    void insertAt(Key const& row, bool below);

    // Deletes rows by key, as one change; focus moves to the row now at the focused row's place, and a selection
    // whose corner is gone ends. Rows that held a value are said in the status line, with "Undo".
    void removeKeys(std::vector<Key> const& keys);

    // Focuses the first editable cell of a row in layout order.
    void focusFirstEditable(Key const& key);

    // Selects a range, and tells the observer when it changed.
    void setSelection(std::optional<CellRange> range);

    // Posts a transient notice, with the choices it offers. One that offers none keeps a live offer to undo a
    // deletion: such a notice (a refusal, a paste that wrote nothing) is no change, so the offer still stands.
    void notice(std::string text, std::vector<StatusEntry> entries = {});

    // A focus move clears a notice, but not one that offers a choice, which lasts until the next change.
    void clearNotice();

    // Ends the offer to undo a deletion, and a notice that offers a choice.
    void clearUndo();

    // A change was made: an earlier deletion is no longer offered for undoing.
    void noteChange() { clearUndo(); }

    // Whether no row operation is offered: the rows are fixed, or not the source's to change.
    [[nodiscard]] bool fixedRows() const { return _options.rowsFixed || !_source->rowsEditable(); }

    // A row's key changed: the focus and an open editor on it take the new key, at the row's place now.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): (`from`, `target`): the old key first, which the one call site (the source's move callback) spells out
    void keyMoved(Key const& from, Key const& target);

    // Moves the focus, and tells the source when the row it is on changed.
    void setPlace(std::optional<GridFocus> place);

    // Lets go of the row an editor was open on, once no editor is open: the sort and the filter place it again.
    void letGo();

    // A cell a walk may stop on: editable and not covered.
    [[nodiscard]] bool editable(CellRef const& cell) const;

    // Commits an open editor: it closes, and an edit is meant when its draft differs from the one it opened on.
    void commit();

    // Flips a Boolean's cell and commits it.
    void toggle(CellRef const& cell);

    // Where a walk lands: an editable cell, a row not fetched yet, or nowhere.
    struct Step {
        enum class Kind : std::uint8_t { Found, Stop, None } kind = Kind::None;
        std::size_t row = 0;
        std::string column;
        std::optional<Key> key;
    };

    // The next editable cell from @p from in the walk's order, by view positions at the moment of the call; a row not
    // fetched yet stops the walk.
    [[nodiscard]] Step next(std::optional<CellRef> const& from, bool forward) const;

    // Lands on where a walk stopped.
    void land(Step const& step);

    // Tab or Shift+Tab: the next editable cell, or out of the table at the ends. Focus on a row not fetched yet moves
    // nowhere until the row arrives.
    KeyOutcome walkFrom(bool forward);

    // Tab past the last editable cell with `appendRows`: a row is added, as one change, and focus goes to its first
    // editable cell. Nothing is added at `maxItems`, or while the rows are fixed.
    bool appendOnWalk();

    // Enter after a commit: down the column, along the row, or nowhere.
    // NOLINTNEXTLINE(readability-function-cognitive-complexity): the three Enter modes each walk a different axis and share the focus and the editable-cell test
    void enterMove(CellRef const& from);

    reactive::Runtime* _rt;
    GridSource* _source;
    GridOptions _options;
    reactive::Signal<std::optional<GridFocus>> _place;
    reactive::Signal<std::optional<CellRef>> _editing;
    reactive::Signal<std::string> _message;
    reactive::Signal<std::uint64_t> _notices;
    reactive::Signal<std::vector<StatusEntry>> _messageEntries;
    reactive::Signal<std::string> _standing;
    reactive::Signal<std::vector<StatusEntry>> _standingEntries;
    reactive::Signal<std::optional<CellRange>> _selection;
    std::function<std::optional<std::string>()> _readClipboard;
    // The summary rows a copy draws its rows from, and a summary cell's text; empty copies data rows only.
    std::shared_ptr<SummaryRows> _summaries;
    std::function<std::string(Value const& record, std::string const& column)> _summaryText;
    std::function<void(std::optional<CellRange> const&)> _selectionObserver;
    // Whether the last deletion is offered for undoing, and the timer that ends the offer.
    bool _undoOffered = false;
    reactive::TimerHandle _undoTimer;
    // The draft the open editor's cell held when it opened.
    std::string _kept;
    // The character an editor was opened with, until its input takes it.
    std::string _typed;
    std::size_t _keptUnit = 0;  // the unit `_kept` was entered in
    // Whether the table has focus: since a click, a key or a move inside it, until focus left it.
    bool _hasFocus = false;
    // The row the source last heard focus is on.
    std::optional<Key> _focusedRow;
    std::shared_ptr<void const> _kept_alive;
};

}  // namespace morph::ui
