// SPDX-License-Identifier: Apache-2.0

#pragma once

/// @file table/sort.hpp
/// @brief Typed sort keys and the chunked, stoppable merge sort over them.
///
/// Each column a sort or filter uses gets a `KeyColumn`: one typed array of
/// keys plus a `CellState` per cell, built once from a snapshot. Comparing two
/// rows is then a direct compare of two keys, with no parsing and no
/// allocation. Exact kinds stay exact: integers, dates and booleans compare as
/// `int64`, decimals and quantities as `Rational` (128-bit cross products);
/// only a `Number` column holds a double.
///
/// Ordering rules, normative for every client and server (spec 7 §5):
/// - an empty or invalid cell sorts after every valid one, and an unloaded cell
///   after every empty or invalid one, in either direction;
/// - each key of a chain has its own direction;
/// - ties break by source row, so the sort is stable.
///
/// See `docs/spec/table/engine.md`.

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <compare>
#include <core/async/StopToken.hpp>
#include <cstddef>
#include <cstdint>
#include <ios>
#include <limits>
#include <locale>
#include <memory>
#include <morph/table/data_source.hpp>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>
#include <version>

namespace morph::table {

// NOLINTBEGIN(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access) -- row and column indices are bounded by the snapshot's own counts, and the sort and filter loops index once per comparison, where at() would check every access

/// @brief A sort key's direction.
enum class SortDirection : std::uint8_t {
    Ascending,   ///< Smallest first.
    Descending,  ///< Largest first. Empty, invalid and unloaded cells still come last.
};

/// @brief One key of a sort chain.
struct SortKey {
    /// @brief The column's id.
    std::string column;
    /// @brief The key's direction.
    SortDirection dir = SortDirection::Ascending;

    /// @brief Member-wise equality.
    /// @param other The key to compare with.
    /// @return `true` when column and direction match.
    [[nodiscard]] bool operator==(SortKey const& other) const = default;
};

/// @brief A multi-key sort, most significant key first. Empty means source order.
using SortChain = std::vector<SortKey>;

/// @brief Whether a cell has a key.
enum class CellState : std::uint8_t {
    Valid,     ///< The cell has a key.
    Empty,     ///< The cell is empty; it sorts with invalid cells.
    Invalid,   ///< The cell could not be read for its column's kind.
    Unloaded,  ///< The cell's value is not loaded yet; it has no key and sorts after every other state.
};

/// @brief A deadline for one step of work; `kNoDeadline` runs to completion.
using Deadline = std::chrono::steady_clock::time_point;

/// @brief The deadline that never passes.
inline constexpr Deadline kNoDeadline = Deadline::max();

namespace detail {

/// @brief Elements of work between two looks at the clock and the stop token:
///        often enough to keep an owner step near its budget, rarely enough
///        that the clock read is noise.
inline constexpr std::size_t kCheckEvery = 2048;

/// @brief Whether a step should return now.
/// @param deadline When the step must end; `kNoDeadline` never passes.
/// @param stop     A stop request ends the step.
/// @return `true` when stop is requested or the deadline has passed.
[[nodiscard]] inline bool shouldYield(Deadline deadline, ::core::async::StopToken const& stop) {
    return stop.stop_requested() || (deadline != kNoDeadline && std::chrono::steady_clock::now() >= deadline);
}

/// @brief The collator to use: the service's, or the default.
/// @param services The services.
/// @return The collator; the default outlives every caller.
[[nodiscard]] inline TextCollator const& collatorOf(Services const& services) {
    return services.collator != nullptr ? *services.collator : *services.collatorOrDefault();
}

/// @brief The date parser to use: the service's, or the default.
/// @param services The services.
/// @return The parser; the default outlives every caller.
[[nodiscard]] inline DateParser const& datesOf(Services const& services) {
    return services.dates != nullptr ? *services.dates : *services.datesOrDefault();
}

/// @brief Parses a whole decimal integer, all of @p text.
/// @param text The text.
/// @return The value, or nothing when @p text is not exactly an integer.
[[nodiscard]] inline std::optional<std::int64_t> parseInteger(std::string_view text) {
    std::int64_t value = 0;
    auto const* const first = std::to_address(text.begin());
    auto const* const last = std::to_address(text.end());
    auto const [ptr, ec] = std::from_chars(first, last, value);
    if (ec != std::errc{} || ptr != last || text.empty()) {
        return std::nullopt;
    }
    return value;
}

/// @brief Parses a floating-point number, all of @p text, through a stream in the classic locale: the fallback of
///        `parseReal` for a standard library without floating-point `from_chars`.
///
/// The classic locale, not the global one: a filter value is the wire's text, so its decimal point is `.` whatever
/// locale the process runs in. Infinity is read as `from_chars` reads it, `inf` or `infinity` in any case with an
/// optional `-`, which a stream does not do itself; so a filter means the same with either reader.
/// @param text The text.
/// @return The value, or nothing when @p text is not exactly a number or is NaN.
[[nodiscard]] inline std::optional<double> parseRealClassic(std::string_view text) {
    if (text.empty() || text.front() == '+' || std::isspace(static_cast<unsigned char>(text.front())) != 0) {
        return std::nullopt;
    }
    {
        bool const negative = text.front() == '-';
        std::string_view const magnitude = negative ? text.substr(1) : text;
        auto const spells = [magnitude](std::string_view word) {
            return std::ranges::equal(magnitude, word, [](char got, char want) {
                return std::tolower(static_cast<unsigned char>(got)) == want;
            });
        };
        if (spells("inf") || spells("infinity")) {
            return negative ? -std::numeric_limits<double>::infinity() : std::numeric_limits<double>::infinity();
        }
    }
    std::istringstream stream{std::string{text}};
    stream.imbue(std::locale::classic());
    double value = 0;
    stream >> std::noskipws >> value;
    if (stream.fail() || stream.peek() != std::char_traits<char>::eof() || std::isnan(value)) {
        return std::nullopt;
    }
    return value;
}

/// @brief Parses a floating-point number, all of @p text.
/// @param text The text.
/// @return The value, or nothing when @p text is not exactly a number or is NaN.
[[nodiscard]] inline std::optional<double> parseReal(std::string_view text) {
#if defined(__cpp_lib_to_chars) && __cpp_lib_to_chars >= 201611L
    double value = 0;
    auto const* const first = std::to_address(text.begin());
    auto const* const last = std::to_address(text.end());
    auto const [ptr, ec] = std::from_chars(first, last, value);
    if (ec != std::errc{} || ptr != last || text.empty() || std::isnan(value)) {
        return std::nullopt;
    }
    return value;
#else
    // libc++ before floating-point from_chars, such as Emscripten's.
    return parseRealClassic(text);
#endif
}

/// @brief Parses an exact number's operand: a decimal (`parseDecimal`), or `numerator/denominator`, two whole numbers,
///        for a value no decimal writes (`1/3`).
/// @param text The operand.
/// @return The value, or nothing when @p text has another form, its denominator is not above zero, or it does not fit.
[[nodiscard]] inline std::optional<math::Rational> parseExact(std::string_view text) {
    auto const slash = text.find('/');
    auto const numerator = parseDecimal(text.substr(0, slash));
    if (!numerator) {
        return std::nullopt;
    }
    if (slash == std::string_view::npos) {
        return *numerator;
    }
    auto const denominator = parseDecimal(text.substr(slash + 1));
    if (!denominator || numerator->decimalPlaces.value != 0 || denominator->decimalPlaces.value != 0 ||
        denominator->numerator <= 0) {
        return std::nullopt;
    }
    auto const quotient = math::checkedDiv(*numerator, *denominator);
    return quotient ? std::optional{*quotient} : std::nullopt;
}

/// @brief Splits a measure operand: a number, or a number, one space and a unit id.
///
/// The form a filter operand on a `Measure` column has on the wire, whatever the user's locale: `"250 g"`,
/// `"0.3 kg"`; a decimal with no unit names the ratio's unit `""`. The number is read by `parseExact`.
/// @param text The operand.
/// @return The amount and the unit's id, or nothing when @p text has another form.
[[nodiscard]] inline std::optional<std::pair<math::Rational, std::string_view>> splitMeasureOperand(
    std::string_view text) {
    auto const space = text.find(' ');
    auto const amount = parseExact(text.substr(0, space));
    if (!amount) {
        return std::nullopt;
    }
    if (space == std::string_view::npos) {
        return std::pair{*amount, std::string_view{}};
    }
    auto const unit = text.substr(space + 1);
    if (unit.empty() || unit.contains(' ')) {
        return std::nullopt;
    }
    return std::pair{*amount, unit};
}

/// @brief The place of a dimension in a `Measure` column: the index its group sorts at.
/// @param info      The column.
/// @param registry  The registry.
/// @param dimension The dimension's name.
/// @return Its index in `info.dimensions`, or in `registry.dimensions()` when the column names none; -1 when the
///         column does not allow it.
[[nodiscard]] inline std::int32_t dimensionPlace(ColumnInfo const& info, UnitRegistry const& registry,
                                                 std::string_view dimension) {
    std::span<std::string const> const order =
        info.dimensions.empty() ? registry.dimensions() : std::span<std::string const>{info.dimensions};
    auto const found = std::ranges::find(order, dimension);
    return found == order.end() ? -1 : static_cast<std::int32_t>(found - order.begin());
}

/// @brief A column of values in pages a later version of the column shares.
///
/// Patching a few rows of a shared column copies the pages those rows are in and no other. Reading a row costs one
/// indirection more than a flat vector, so this holds the keys that are expensive to copy, strings and cells; the
/// arithmetic keys, whose copy is one block copy, stay flat.
///
/// A column writes only pages it allocated itself: one it took from another version is copied before the first
/// write, so a version someone reads never changes. Not copyable, because a copy of a column that is still written
/// would share pages its source writes in place; `share` is for a source that is immutable from then on.
/// @tparam T The value type.
template <typename T>
class PagedKeys {
public:
    /// @brief Rows per page: small enough that one changed row copies little, large enough that the page table of
    ///        100,000 rows stays under a thousand entries.
    static constexpr std::size_t kPageRows = 128;

    PagedKeys() = default;
    PagedKeys(PagedKeys const&) = delete;
    PagedKeys& operator=(PagedKeys const&) = delete;
    /// @brief Takes the pages of another column.
    PagedKeys(PagedKeys&&) noexcept = default;
    /// @brief Takes the pages of another column.
    /// @return This column.
    PagedKeys& operator=(PagedKeys&&) noexcept = default;
    ~PagedKeys() = default;

    /// @brief A column of @p rows default values.
    /// @param rows Row count.
    explicit PagedKeys(std::size_t rows) {
        auto const pages = (rows + kPageRows - 1) / kPageRows;
        _pages.reserve(pages);
        _writable.reserve(pages);
        for (std::size_t page = 0; page < pages; ++page) {
            // Default-initialised: each value's own constructor sets it, and zeroing the page first is work twice.
            _pages.push_back(std::make_shared_for_overwrite<Page>());
            _writable.push_back(_pages.back().get());
        }
    }

    /// @brief Another version of this column, holding the same pages. This column must not be written afterwards.
    /// @return The version.
    [[nodiscard]] PagedKeys share() const {
        PagedKeys out;
        out._pages = _pages;
        out._writable.assign(_pages.size(), nullptr);
        return out;
    }

    /// @brief One row's value.
    /// @param row The row, below the row count.
    /// @return The value.
    [[nodiscard]] T const& operator[](std::size_t row) const {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-constant-array-index) -- the remainder is below the page's size
        return (*_pages[row / kPageRows])[row % kPageRows];
    }

    /// @brief One row's value to write, on a copy of its page when another version holds the page too.
    /// @param row The row, below the row count.
    /// @return The value, in a page of this column alone.
    [[nodiscard]] T& writable(std::size_t row) {
        auto const page = row / kPageRows;
        if (_writable[page] == nullptr) {
            _pages[page] = std::make_shared<Page>(*_pages[page]);
            _writable[page] = _pages[page].get();
        }
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-constant-array-index) -- the remainder is below the page's size
        return (*_writable[page])[row % kPageRows];
    }

    /// @brief Whether the column holds no page.
    /// @return `true` for a column of no rows, or one never built.
    [[nodiscard]] bool empty() const noexcept { return _pages.empty(); }

private:
    using Page = std::array<T, kPageRows>;

    std::vector<std::shared_ptr<Page>> _pages;
    // The pages allocated here; null for one another version may hold.
    std::vector<Page*> _writable;
};

}  // namespace detail

/// @brief Which of the three strings a `Text` column can keep per row a reader needs. A column of another kind has one
///        key, which every part stands for.
struct KeyParts {
    /// @brief The collation key, which a sort compares.
    bool order = false;
    /// @brief The fold, which text filters and a values list compare.
    bool folded = false;
    /// @brief The text itself, which case-sensitive filters compare.
    bool raw = false;

    /// @brief Every part.
    /// @return All three.
    [[nodiscard]] static constexpr KeyParts all() noexcept { return {.order = true, .folded = true, .raw = true}; }

    /// @brief Whether nothing @p needed names is missing here.
    /// @param needed The parts to look for.
    /// @return `true` when every one is here.
    [[nodiscard]] constexpr bool covers(KeyParts needed) const noexcept {
        return (order || !needed.order) && (folded || !needed.folded) && (raw || !needed.raw);
    }

    /// @brief The parts here or in @p other.
    /// @param other More parts.
    /// @return The union.
    [[nodiscard]] constexpr KeyParts with(KeyParts other) const noexcept {
        return {.order = order || other.order, .folded = folded || other.folded, .raw = raw || other.raw};
    }

    /// @brief The parts here that are not in @p other.
    /// @param other The parts to leave out.
    /// @return The difference.
    [[nodiscard]] constexpr KeyParts without(KeyParts other) const noexcept {
        return {.order = order && !other.order, .folded = folded && !other.folded, .raw = raw && !other.raw};
    }

    /// @brief Member-wise equality.
    /// @param other The parts to compare with.
    /// @return `true` when the same parts are named.
    [[nodiscard]] bool operator==(KeyParts const& other) const = default;
};

/// @brief A column whose keys something reads, and the parts of them it reads.
struct ColumnKeys {
    /// @brief The column's index.
    std::size_t column = 0;
    /// @brief The parts.
    KeyParts parts;
};

/// @brief One column's keys, built once and shared, immutable, between jobs.
///
/// Exactly one of the typed arrays is filled, chosen by the column's kind:
/// `ints` for `Integer`, `Key`, `Date`, `DateTime` and `Bool`; `exact` for
/// `Decimal` and `Quantity`; `reals` for `Number`; `text`, `folded` and `raw`
/// for `Text`, of which only those `parts` names; `cells` for a `Custom` column with a known comparator, and
/// `text` for one without (ordered by display text); `exact` and `places` for
/// `Measure`, whose key is the pair of its dimension's place and its amount in
/// the dimension's base unit.
///
/// A column is written while it is built and immutable once shared. A later version of it is made by `patched` or
/// `completed`, which leave the version they start from as it was.
struct KeyColumn {
    /// @brief The column's kind.
    ColumnKind kind = ColumnKind::Text;
    /// @brief The parts a `Text` column was built with; its other strings are not there to read.
    KeyParts parts = KeyParts::all();
    /// @brief The state of each row's cell.
    std::vector<CellState> states;
    /// @brief Integer keys.
    std::vector<std::int64_t> ints;
    /// @brief Exact keys; a measure's amount in its dimension's base unit.
    std::vector<math::Rational> exact;
    /// @brief A `Measure` column's places: each row's dimension, as its index among the column's dimensions.
    std::vector<std::uint32_t> places;
    /// @brief A `Measure` column's dimension place of each unit, by unit number: -1 for a tombstone or a dimension
    ///        the column does not allow. Built once from the registry, so a cell's unit is read by its number.
    std::vector<std::int32_t> unitPlaces;
    /// @brief A `Measure` column's factor of each unit to its dimension's base, by unit number.
    std::vector<math::Rational> unitFactors;
    /// @brief Floating-point keys.
    std::vector<double> reals;
    /// @brief Collation keys.
    detail::PagedKeys<std::string> text;
    /// @brief Primary-strength folds, which text filters match.
    detail::PagedKeys<std::string> folded;
    /// @brief The text as the source gave it, for case-sensitive filters.
    detail::PagedKeys<std::string> raw;
    /// @brief Cells of a `Custom` column with a comparator.
    detail::PagedKeys<Cell> cells;
    /// @brief The comparator of a `Custom` column, or empty.
    CellComparator comparator;

    /// @brief Whether this column orders `Custom` cells through a comparator.
    /// @return `true` when `comparator` is set.
    [[nodiscard]] bool usesComparator() const noexcept { return static_cast<bool>(comparator); }

    /// @brief An empty key column for @p info, sized for @p rows rows.
    /// @param info     The column.
    /// @param services Where a `Custom` column's comparator is looked up.
    /// @param rows     Row count.
    /// @param parts    What a `Text` column keeps; without any, its cells' states alone.
    /// @return The column, every cell `Empty` until built.
    [[nodiscard]] static KeyColumn forColumn(ColumnInfo const& info, Services const& services, std::size_t rows,
                                             KeyParts parts = KeyParts::all()) {
        KeyColumn out;
        out.kind = info.kind;
        out.parts = info.kind == ColumnKind::Text ? parts : KeyParts::all();
        out.states.assign(rows, CellState::Empty);
        switch (info.kind) {
            case ColumnKind::Integer:
            case ColumnKind::Key:
            case ColumnKind::Date:
            case ColumnKind::DateTime:
            case ColumnKind::Bool:
                out.ints.assign(rows, 0);
                break;
            case ColumnKind::Decimal:
            case ColumnKind::Quantity:
                out.exact.assign(rows, math::Rational{});
                break;
            case ColumnKind::Number:
                out.reals.assign(rows, 0.0);
                break;
            case ColumnKind::Text:
                if (parts.order) {
                    out.text = detail::PagedKeys<std::string>{rows};
                }
                if (parts.folded) {
                    out.folded = detail::PagedKeys<std::string>{rows};
                }
                if (parts.raw) {
                    out.raw = detail::PagedKeys<std::string>{rows};
                }
                break;
            case ColumnKind::Custom:
                if (auto const found = services.comparators.find(info.comparator);
                    found != services.comparators.end() && found->second) {
                    out.comparator = found->second;
                    out.cells = detail::PagedKeys<Cell>{rows};
                } else {
                    out.text = detail::PagedKeys<std::string>{rows};
                }
                break;
            case ColumnKind::Measure:
                out.exact.assign(rows, math::Rational{});
                out.places.assign(rows, 0);
                if (services.units != nullptr) {
                    auto const& registry = *services.units;
                    out.unitPlaces.assign(registry.size(), -1);
                    out.unitFactors.assign(registry.size(), math::Rational{});
                    for (UnitId unit = 0; unit < registry.size(); ++unit) {
                        if (registry.contains(unit)) {
                            auto const& known = registry.info(unit);
                            out.unitPlaces[unit] = detail::dimensionPlace(info, registry, known.dimension);
                            out.unitFactors[unit] = known.toBase;
                        }
                    }
                }
                break;
            default:
                break;
        }
        return out;
    }

    /// @brief Rebuilds the key of one row from @p cell.
    /// @param row      Row index.
    /// @param cell     The row's cell.
    /// @param info     The column.
    /// @param services Collator and date parser; a null member means its default.
    void set(std::size_t row, Cell const& cell, ColumnInfo const& info, Services const& services) {
        states[row] = read(row, cell, info, services);
    }

    /// @brief @p base with the keys of some rows replaced: @p base itself when none of them differs.
    ///
    /// Copies the flat arrays, and of the paged ones the pages a changed key is in. A key that reads as before is
    /// not written, so an update of other columns of a row copies nothing here.
    /// @param base  The column to patch; not changed.
    /// @param rows  The rows, each below the row count.
    /// @param fresh The new keys: row `i` of it is the key of `rows[i]`. Built by `forColumn` for the same column,
    ///              services and parts as @p base.
    /// @return The patched column.
    [[nodiscard]] static std::shared_ptr<KeyColumn const> patched(std::shared_ptr<KeyColumn const> base,
                                                                  std::span<std::uint32_t const> rows,
                                                                  KeyColumn const& fresh) {
        std::shared_ptr<KeyColumn> out;
        for (std::size_t at = 0; at < rows.size(); ++at) {
            if (base->sameKey(rows[at], fresh, at)) {
                continue;
            }
            if (out == nullptr) {
                out = std::make_shared<KeyColumn>(base->version());
            }
            out->take(rows[at], fresh, at);
        }
        return out == nullptr ? std::move(base) : out;
    }

    /// @brief A `Text` column with the parts of another added to its own.
    /// @param base  The column to complete; not changed.
    /// @param extra The missing parts, built over the same rows.
    /// @return A column with both; the strings are shared with @p base, or moved from @p extra.
    [[nodiscard]] static std::shared_ptr<KeyColumn const> completed(KeyColumn const& base, KeyColumn extra) {
        auto out = std::make_shared<KeyColumn>(base.version());
        if (extra.parts.order) {
            out->text = std::move(extra.text);
        }
        if (extra.parts.folded) {
            out->folded = std::move(extra.folded);
        }
        if (extra.parts.raw) {
            out->raw = std::move(extra.raw);
        }
        out->parts = base.parts.with(extra.parts);
        return out;
    }

private:
    // Another version of this column, sharing its pages; this one is immutable from here on.
    [[nodiscard]] KeyColumn version() const {
        KeyColumn out;
        out.kind = kind;
        out.parts = parts;
        out.states = states;
        out.ints = ints;
        out.exact = exact;
        out.places = places;
        out.unitPlaces = unitPlaces;
        out.unitFactors = unitFactors;
        out.reals = reals;
        out.text = text.share();
        out.folded = folded.share();
        out.raw = raw.share();
        out.cells = cells.share();
        out.comparator = comparator;
        return out;
    }

    // Whether row `row` here and row `from` of `other` read the same to every reader. Stricter than the keys' own
    // equality where that hides a difference someone can see: a decimal's places, the sign of a zero.
    [[nodiscard]] bool sameKey(std::size_t row, KeyColumn const& other, std::size_t from) const {
        if (states[row] != other.states[from]) {
            return false;
        }
        if (states[row] != CellState::Valid) {
            return true;
        }
        auto const sameExact = [&] {
            auto const& left = exact[row];
            auto const& right = other.exact[from];
            return left.numerator == right.numerator && left.denominator == right.denominator &&
                   left.decimalPlaces.value == right.decimalPlaces.value;
        };
        switch (kind) {
            case ColumnKind::Integer:
            case ColumnKind::Key:
            case ColumnKind::Date:
            case ColumnKind::DateTime:
            case ColumnKind::Bool:
                return ints[row] == other.ints[from];
            case ColumnKind::Decimal:
            case ColumnKind::Quantity:
                return sameExact();
            case ColumnKind::Number:
                return std::bit_cast<std::uint64_t>(reals[row]) == std::bit_cast<std::uint64_t>(other.reals[from]);
            case ColumnKind::Text:
                return (!parts.order || text[row] == other.text[from]) &&
                       (!parts.folded || folded[row] == other.folded[from]) &&
                       (!parts.raw || raw[row] == other.raw[from]);
            case ColumnKind::Custom:
                // A host's comparator may read anything of a cell, and a cell's equality looks past some of it.
                return !usesComparator() && text[row] == other.text[from];
            case ColumnKind::Measure:
                return places[row] == other.places[from] && sameExact();
            default:
                return false;
        }
    }

    // Writes row `from` of `other` as row `row` here.
    void take(std::size_t row, KeyColumn const& other, std::size_t from) {
        states[row] = other.states[from];
        if (states[row] != CellState::Valid) {
            return;
        }
        switch (kind) {
            case ColumnKind::Integer:
            case ColumnKind::Key:
            case ColumnKind::Date:
            case ColumnKind::DateTime:
            case ColumnKind::Bool:
                ints[row] = other.ints[from];
                break;
            case ColumnKind::Measure:
                places[row] = other.places[from];
                exact[row] = other.exact[from];
                break;
            case ColumnKind::Decimal:
            case ColumnKind::Quantity:
                exact[row] = other.exact[from];
                break;
            case ColumnKind::Number:
                reals[row] = other.reals[from];
                break;
            case ColumnKind::Text:
                if (parts.order) {
                    text.writable(row) = other.text[from];
                }
                if (parts.folded) {
                    folded.writable(row) = other.folded[from];
                }
                if (parts.raw) {
                    raw.writable(row) = other.raw[from];
                }
                break;
            case ColumnKind::Custom:
                if (usesComparator()) {
                    cells.writable(row) = other.cells[from];
                } else {
                    text.writable(row) = other.text[from];
                }
                break;
            default:
                break;
        }
    }

    [[nodiscard]] CellState read(std::size_t row, Cell const& cell, ColumnInfo const& info, Services const& services) {
        // Before the kind: every kind treats an unloaded cell alike, and none stores a key for it.
        if (std::holds_alternative<Unloaded>(cell)) {
            return CellState::Unloaded;
        }
        if (std::holds_alternative<std::monostate>(cell)) {
            return CellState::Empty;
        }
        auto const* const textCell = std::get_if<std::string>(&cell);
        if (textCell != nullptr && textCell->empty()) {
            return CellState::Empty;
        }
        switch (kind) {
            case ColumnKind::Integer:
            case ColumnKind::Key:
                return readInteger(row, cell);
            case ColumnKind::Decimal:
            case ColumnKind::Quantity:
                return readExact(row, cell);
            case ColumnKind::Number:
                return readReal(row, cell);
            case ColumnKind::Text:
                return readText(row, cell, services);
            case ColumnKind::Date:
            case ColumnKind::DateTime:
                return readDate(row, cell, info, services);
            case ColumnKind::Bool:
                return readBool(row, cell);
            case ColumnKind::Custom:
                return readCustom(row, cell, services);
            case ColumnKind::Measure:
                return readMeasure(row, cell, services);
            default:
                break;
        }
        return CellState::Invalid;
    }

    // Any cell's display text, in the parts the column keeps.
    [[nodiscard]] CellState readText(std::size_t row, Cell const& cell, Services const& services) {
        if (parts == KeyParts{}) {
            return CellState::Valid;
        }
        auto const* const textCell = std::get_if<std::string>(&cell);
        std::string const formatted = textCell != nullptr ? std::string{} : displayText(cell);
        std::string const& shown = textCell != nullptr ? *textCell : formatted;
        auto const& collator = detail::collatorOf(services);
        if (parts.order) {
            text.writable(row) = collator.sortKey(shown);
        }
        if (parts.folded) {
            folded.writable(row) = collator.fold(shown);
        }
        if (parts.raw) {
            raw.writable(row) = shown;
        }
        return CellState::Valid;
    }

    // The cell a host's comparator reads, or the display text's collation key when there is none.
    [[nodiscard]] CellState readCustom(std::size_t row, Cell const& cell, Services const& services) {
        if (usesComparator()) {
            cells.writable(row) = cell;
        } else {
            text.writable(row) = detail::collatorOf(services).sortKey(displayText(cell));
        }
        return CellState::Valid;
    }

    // A measure, a plain number (the ratio's unit, number 0) or an operand's text. A measure's unit is read by its
    // number through the tables `forColumn` built, so building keys looks no unit up by its id.
    [[nodiscard]] CellState readMeasure(std::size_t row, Cell const& cell, Services const& services) {
        math::Rational amount;
        UnitId unit = 0;
        if (auto const* const value = std::get_if<Measure>(&cell)) {
            amount = value->amount;
            unit = value->unit;
        } else if (auto const* const exactValue = std::get_if<math::Rational>(&cell)) {
            amount = *exactValue;
        } else if (auto const* const integer = std::get_if<std::int64_t>(&cell)) {
            amount = math::Rational{*integer, math::DecimalPlaces{0}};
        } else if (auto const* const textValue = std::get_if<std::string>(&cell)) {
            auto const operand = detail::splitMeasureOperand(*textValue);
            auto const found =
                operand && services.units != nullptr ? services.units->find(operand->second) : std::nullopt;
            if (!found) {
                return CellState::Invalid;
            }
            amount = operand->first;
            unit = *found;
        } else {
            return CellState::Invalid;
        }
        if (unit >= unitPlaces.size() || unitPlaces[unit] < 0) {
            return CellState::Invalid;
        }
        // Checked: a product that does not fit is an invalid cell, as for a quantity.
        auto const base = math::checkedMul(amount, unitFactors[unit]);
        if (!base) {
            return CellState::Invalid;
        }
        exact[row] = *base;
        places[row] = static_cast<std::uint32_t>(unitPlaces[unit]);
        return CellState::Valid;
    }

    [[nodiscard]] CellState readInteger(std::size_t row, Cell const& cell) {
        if (auto const* value = std::get_if<std::int64_t>(&cell)) {
            ints[row] = *value;
            return CellState::Valid;
        }
        if (auto const* value = std::get_if<math::Rational>(&cell); value != nullptr && value->isInteger()) {
            ints[row] = value->numerator;
            return CellState::Valid;
        }
        if (auto const* value = std::get_if<std::string>(&cell)) {
            if (auto const parsed = detail::parseInteger(*value)) {
                ints[row] = *parsed;
                return CellState::Valid;
            }
        }
        return CellState::Invalid;
    }

    [[nodiscard]] CellState readExact(std::size_t row, Cell const& cell) {
        if (auto const* value = std::get_if<math::Rational>(&cell)) {
            exact[row] = *value;
            return CellState::Valid;
        }
        if (auto const* value = std::get_if<QuantityCell>(&cell)) {
            // Checked: a product that does not fit int64 is an invalid cell, not
            // a saturated value that would sort as the largest quantity.
            auto const canonical = math::checkedMul(value->amount, value->toCanonical);
            if (!canonical) {
                return CellState::Invalid;
            }
            exact[row] = *canonical;
            return CellState::Valid;
        }
        if (auto const* value = std::get_if<std::int64_t>(&cell)) {
            exact[row] = math::Rational{*value, math::DecimalPlaces{0}};
            return CellState::Valid;
        }
        if (auto const* value = std::get_if<std::string>(&cell)) {
            if (auto const parsed = parseDecimal(*value)) {
                exact[row] = *parsed;
                return CellState::Valid;
            }
        }
        return CellState::Invalid;
    }

    [[nodiscard]] CellState readReal(std::size_t row, Cell const& cell) {
        std::optional<double> value;
        if (auto const* real = std::get_if<double>(&cell)) {
            value = *real;
        } else if (auto const* integer = std::get_if<std::int64_t>(&cell)) {
            value = static_cast<double>(*integer);
        } else if (auto const* exactValue = std::get_if<math::Rational>(&cell)) {
            value = exactValue->toDouble(math::kMaxDecimalPlaces + 1);
        } else if (auto const* textValue = std::get_if<std::string>(&cell)) {
            value = detail::parseReal(*textValue);
        }
        if (!value || std::isnan(*value)) {
            return CellState::Invalid;
        }
        reals[row] = *value;
        return CellState::Valid;
    }

    [[nodiscard]] CellState readDate(std::size_t row, Cell const& cell, ColumnInfo const& info,
                                     Services const& services) {
        if (auto const* value = std::get_if<std::int64_t>(&cell)) {
            ints[row] = *value;
            return CellState::Valid;
        }
        if (auto const* value = std::get_if<std::string>(&cell)) {
            auto const& parser = detail::datesOf(services);
            auto const parsed = kind == ColumnKind::Date ? parser.parseDate(*value, info.format)
                                                         : parser.parseDateTime(*value, info.format);
            if (parsed) {
                ints[row] = *parsed;
                return CellState::Valid;
            }
        }
        return CellState::Invalid;
    }

    [[nodiscard]] CellState readBool(std::size_t row, Cell const& cell) {
        if (auto const* value = std::get_if<bool>(&cell)) {
            ints[row] = *value ? 1 : 0;
            return CellState::Valid;
        }
        if (auto const* value = std::get_if<std::int64_t>(&cell); value != nullptr && (*value == 0 || *value == 1)) {
            ints[row] = *value;
            return CellState::Valid;
        }
        if (auto const* value = std::get_if<std::string>(&cell);
            value != nullptr && (*value == "true" || *value == "false")) {
            ints[row] = *value == "true" ? 1 : 0;
            return CellState::Valid;
        }
        return CellState::Invalid;
    }
};

/// @brief Builds the keys of rows `[first, last)` of one column into @p out.
/// @param snapshot The rows.
/// @param column   Column index in the snapshot.
/// @param info     The column.
/// @param services Collator and date parser; a null member means its default.
/// @param first    First row.
/// @param last     One past the last row.
/// @param out      A column from `KeyColumn::forColumn` sized for the snapshot.
inline void buildKeys(RowSnapshot const& snapshot, std::size_t column, ColumnInfo const& info,
                      Services const& services, std::size_t first, std::size_t last, KeyColumn& out) {
    struct Sink final : ColumnSink {
        Sink(KeyColumn& keys, ColumnInfo const& column, Services const& with)
            : out{&keys}, info{&column}, services{&with} {}
        void cells(std::size_t firstRow, std::span<Cell const> run) override {
            for (std::size_t i = 0; i < run.size(); ++i) {
                out->set(firstRow + i, run[i], *info, *services);
            }
        }
        KeyColumn* out;
        ColumnInfo const* info;
        Services const* services;
    };
    Sink sink{out, info, services};
    snapshot.readColumn(column, sink, first, last);
}

/// @brief Compares two rows' keys in one column: valid cells first, then empty
///        and invalid ones, then unloaded ones, in either direction.
/// @param keys The column's keys.
/// @param left  One row.
/// @param right Another row.
/// @param dir   The key's direction; it does not move empty, invalid or unloaded cells.
/// @return Negative, zero or positive as row @p left orders before, with, or after @p right.
[[nodiscard]] inline int compareKeys(KeyColumn const& keys, std::uint32_t left, std::uint32_t right,
                                     SortDirection dir) {
    // Valid 0; Empty and Invalid 1 (they tie); Unloaded 2 (they tie). Ranks never flip with the direction, so an
    // unloaded cell is never placed among the empties it might not belong to.
    auto const rank = [](CellState state) {
        switch (state) {
            case CellState::Valid:
                return 0;
            case CellState::Unloaded:
                return 2;
            case CellState::Empty:
            case CellState::Invalid:
            default:
                return 1;
        }
    };
    int const rankA = rank(keys.states[left]);
    int const rankB = rank(keys.states[right]);
    if (rankA != rankB) {
        return rankA < rankB ? -1 : 1;
    }
    if (rankA != 0) {
        return 0;
    }
    auto const sign = [](auto ordering) -> int {
        if (std::is_lt(ordering)) {
            return -1;
        }
        return std::is_gt(ordering) ? 1 : 0;
    };
    int result = 0;
    switch (keys.kind) {
        case ColumnKind::Integer:
        case ColumnKind::Key:
        case ColumnKind::Date:
        case ColumnKind::DateTime:
        case ColumnKind::Bool:
            result = sign(keys.ints[left] <=> keys.ints[right]);
            break;
        case ColumnKind::Decimal:
        case ColumnKind::Quantity:
            result = sign(keys.exact[left] <=> keys.exact[right]);
            break;
        case ColumnKind::Number:
            // Adding zero makes both zeros one, as the filters and the distinct values have them.
            result = sign(std::strong_order(keys.reals[left] + 0.0, keys.reals[right] + 0.0));
            break;
        case ColumnKind::Text:
            result = sign(keys.text[left].compare(keys.text[right]) <=> 0);
            break;
        case ColumnKind::Custom:
            result = keys.usesComparator() ? sign(keys.comparator(keys.cells[left], keys.cells[right]))
                                           : sign(keys.text[left].compare(keys.text[right]) <=> 0);
            break;
        case ColumnKind::Measure:
            // Dimensions keep their declared order in either direction: comparing kilograms with percent means
            // nothing, so there is nothing to reverse between them.
            if (keys.places[left] != keys.places[right]) {
                return keys.places[left] < keys.places[right] ? -1 : 1;
            }
            result = sign(keys.exact[left] <=> keys.exact[right]);
            break;
        default:
            break;
    }
    return dir == SortDirection::Descending ? -result : result;
}

/// @brief A sort chain resolved to key columns: the comparator of a sort.
///
/// Holds pointers to key columns it does not own; whoever builds it keeps the
/// columns alive for as long as it is used.
class RowOrder {
public:
    /// @brief One resolved key.
    struct Key {
        /// @brief The column's keys.
        KeyColumn const* keys = nullptr;
        /// @brief The key's direction.
        SortDirection dir = SortDirection::Ascending;
    };

    /// @brief Source order.
    RowOrder() = default;

    /// @brief An order over resolved keys, most significant first.
    /// @param keys The keys.
    explicit RowOrder(std::vector<Key> keys) : _keys{std::move(keys)} {}

    /// @brief Whether row @p a orders before row @p b. Ties break by source
    ///        row, so this is a strict total order and every sort is stable.
    /// @param left  One row.
    /// @param right Another row.
    /// @return `true` when @p left comes first.
    [[nodiscard]] bool operator()(std::uint32_t left, std::uint32_t right) const {
        for (auto const& key : _keys) {
            if (int const result = compareKeys(*key.keys, left, right, key.dir); result != 0) {
                return result < 0;
            }
        }
        return left < right;
    }

    /// @brief Whether this is source order.
    /// @return `true` when no key is set.
    [[nodiscard]] bool empty() const noexcept { return _keys.empty(); }

private:
    std::vector<Key> _keys;
};

/// @brief A bottom-up merge sort over row indices that can stop and resume.
///
/// Runs of `kRun` rows are sorted first, then merged pass by pass. `run`
/// returns at a deadline or a stop request and continues from there on the
/// next call, which is how the engine sorts 100,000 rows on an owner thread
/// in frame-sized steps, or abandons a superseded sort on a worker.
class ChunkedMergeSort {
public:
    /// @brief Rows per initial run.
    static constexpr std::size_t kRun = 512;

    /// @brief Prepares to sort @p rows by @p order.
    /// @param rows  Row indices to sort.
    /// @param order The comparator; its key columns must outlive the sort.
    ChunkedMergeSort(std::vector<std::uint32_t> rows, RowOrder order)
        : _rows{std::move(rows)}, _order{std::move(order)} {
        _buffer.resize(_rows.size());
    }

    /// @brief Sorts until done, the deadline passes, or a stop is requested.
    /// @param deadline When to yield.
    /// @param stop     A stop request ends the step early.
    /// @return `true` when the rows are sorted.
    bool run(Deadline deadline, ::core::async::StopToken const& stop) {
        return sortRuns(deadline, stop) && mergePasses(deadline, stop);
    }

    /// @brief Whether the sort has finished.
    /// @return `true` once `run` returned `true`.
    [[nodiscard]] bool done() const noexcept { return _runStart >= _rows.size() && _width >= _rows.size(); }

    /// @brief The sorted rows. Valid once `done()`.
    /// @return The rows, moved out.
    [[nodiscard]] std::vector<std::uint32_t> take() && { return std::move(_rows); }

private:
    // Phase one: sorts each run of kRun rows in place.
    bool sortRuns(Deadline deadline, ::core::async::StopToken const& stop) {
        auto const count = _rows.size();
        std::size_t work = 0;
        while (_runStart < count) {
            auto const end = std::min(_runStart + kRun, count);
            std::sort(_rows.begin() + static_cast<std::ptrdiff_t>(_runStart),
                      _rows.begin() + static_cast<std::ptrdiff_t>(end), _order);
            work += end - _runStart;
            _runStart = end;
            if (work >= detail::kCheckEvery && detail::shouldYield(deadline, stop)) {
                return false;
            }
        }
        return true;
    }

    // Phase two: merges runs pass by pass, doubling their width.
    bool mergePasses(Deadline deadline, ::core::async::StopToken const& stop) {
        auto const count = _rows.size();
        while (_width < count) {
            while (_mergeAt < count) {
                if (!mergeOne(deadline, stop)) {
                    return false;
                }
            }
            _rows.swap(_buffer);
            _width *= 2;
            _mergeAt = 0;
            if (_width < count && detail::shouldYield(deadline, stop)) {
                return false;
            }
        }
        return true;
    }

    // Merges the two runs at `_mergeAt` into the buffer, resuming a merge a
    // previous step left half done.
    bool mergeOne(Deadline deadline, ::core::async::StopToken const& stop) {
        auto const count = _rows.size();
        if (!_merging) {
            _left = _mergeAt;
            _leftEnd = std::min(_mergeAt + _width, count);
            _right = _leftEnd;
            _rightEnd = std::min(_mergeAt + (2 * _width), count);
            _out = _mergeAt;
            _merging = true;
        }
        // The count runs across merges: a pass of narrow runs merges many
        // short pairs, and a per-merge count would never reach a check.
        while (_left < _leftEnd && _right < _rightEnd) {
            _buffer[_out++] = _order(_rows[_right], _rows[_left]) ? _rows[_right++] : _rows[_left++];
            if (++_work % detail::kCheckEvery == 0 && detail::shouldYield(deadline, stop)) {
                return false;
            }
        }
        std::copy(_rows.begin() + static_cast<std::ptrdiff_t>(_left),
                  _rows.begin() + static_cast<std::ptrdiff_t>(_leftEnd),
                  _buffer.begin() + static_cast<std::ptrdiff_t>(_out));
        _out += _leftEnd - _left;
        _left = _leftEnd;
        std::copy(_rows.begin() + static_cast<std::ptrdiff_t>(_right),
                  _rows.begin() + static_cast<std::ptrdiff_t>(_rightEnd),
                  _buffer.begin() + static_cast<std::ptrdiff_t>(_out));
        _out += _rightEnd - _right;
        _right = _rightEnd;
        _merging = false;
        _mergeAt = _rightEnd;
        return true;
    }

    std::vector<std::uint32_t> _rows;
    std::vector<std::uint32_t> _buffer;
    RowOrder _order;
    std::size_t _runStart = 0;
    std::size_t _width = kRun;
    std::size_t _mergeAt = 0;
    bool _merging = false;
    std::size_t _left = 0;
    std::size_t _leftEnd = 0;
    std::size_t _right = 0;
    std::size_t _rightEnd = 0;
    std::size_t _out = 0;
    std::size_t _work = 0;
};

/// @brief Sorts @p rows by @p order in one call.
/// @param rows  Row indices.
/// @param order The comparator.
/// @return The sorted rows.
[[nodiscard]] inline std::vector<std::uint32_t> sortRows(std::vector<std::uint32_t> rows, RowOrder order) {
    ChunkedMergeSort sort{std::move(rows), std::move(order)};
    static_cast<void>(sort.run(kNoDeadline, ::core::async::StopToken{}));
    return std::move(sort).take();
}

// NOLINTEND(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)

}  // namespace morph::table

/// @brief JSON names of `morph::table::SortDirection`: `asc` and `desc`.
template <>
struct glz::meta<morph::table::SortDirection> {
    using enum morph::table::SortDirection;
    /// @brief Each enumerator after its JSON name.
    static constexpr auto value = glz::enumerate("asc", Ascending, "desc", Descending);
};
