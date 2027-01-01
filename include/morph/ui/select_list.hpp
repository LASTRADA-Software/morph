// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <morph/export.hpp>
#include <morph/ui/view.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace morph::ui {

/// @brief A part of a text that matches what the user searched for, in bytes of its UTF-8.
struct TextMatch {
    /// @brief The first byte.
    std::size_t begin = 0;
    /// @brief The number of bytes, at least 1.
    std::size_t size = 0;

    /// @brief Memberwise equality.
    /// @param other The part to compare with.
    /// @return Whether both are the same part.
    [[nodiscard]] bool operator==(TextMatch const& other) const = default;
};

/// @brief The places where @p text contains @p searched, whatever the case of ASCII and Latin-1 letters, from the
///        first on and without overlaps.
/// @param text     The text.
/// @param searched What is searched for; empty is found nowhere.
/// @return The places, ascending; they start and end between characters when both texts are valid UTF-8.
[[nodiscard]] MORPH_API std::vector<TextMatch> matchesIn(std::string_view text, std::string_view searched);

/// @brief One row of a select's open list: the heading of a group, or an option.
struct SelectRow {
    /// @brief Whether it is a group's heading, which cannot be chosen.
    bool heading = false;
    /// @brief An option's index in the options; a heading has the index of its first option.
    std::size_t option = 0;
    /// @brief How many of the rows below a heading are its options; 0 for an option.
    std::size_t count = 0;
    /// @brief Where an option's label matches the search text.
    // NOLINTNEXTLINE(readability-redundant-member-init): a designated initializer may leave it out
    std::vector<TextMatch> labelMatches{};
    /// @brief Where an option's detail matches the search text.
    // NOLINTNEXTLINE(readability-redundant-member-init): a designated initializer may leave it out
    std::vector<TextMatch> detailMatches{};

    /// @brief Memberwise equality.
    /// @param other The row to compare with.
    /// @return Whether both are the same row.
    [[nodiscard]] bool operator==(SelectRow const& other) const = default;
};

/// @brief The rows of a select's open list.
///
/// Options without a `group` come first, then each group under its heading: groups in the order their first option has
/// in @p options, options of a group in their own order. With `SelectSearch::Client` only the options whose label or
/// detail contains @p searched are listed, and a group without one has no heading. Other searches list every option.
/// The matches are marked whatever the search.
/// @param options  The options.
/// @param search   Who filters.
/// @param searched The search text.
/// @return The rows, in order.
[[nodiscard]] MORPH_API std::vector<SelectRow> selectRows(std::vector<SelectOption> const& options,
                                                          SelectSearch search, std::string_view searched);

/// @brief A move of the highlight in a select's open list; each frontend maps its own key events onto these.
enum class SelectMove : std::uint8_t {
    Up,        ///< The option before.
    Down,      ///< The option after.
    PageUp,    ///< As many rows up as the list shows, less one.
    PageDown,  ///< As many rows down as the list shows, less one.
    First,     ///< The first option.
    Last,      ///< The last option.
};

/// @brief The state of a drop-down whose list has a search line, groups, details, or several chosen options: what it
///        lists, the highlighted row, the chosen keys in the order chosen, and what its closed field shows.
///
/// Both frontends and the recording backend draw from one of these, so they agree on all of it. It runs no handler and
/// knows no toolkit. The highlight is always on an option while there is one, and never on a heading.
class MORPH_API SelectList {
public:
    /// @brief Sets who filters the options; set once, before the options.
    /// @param search The search.
    void setSearch(SelectSearch search);

    /// @brief Who filters the options.
    /// @return It.
    [[nodiscard]] SelectSearch search() const noexcept { return _search; }

    /// @brief Sets whether several options can be chosen; set once, before the options.
    /// @param multiple Whether they can.
    void setMultiple(bool multiple) noexcept { _multiple = multiple; }

    /// @brief Whether several options can be chosen.
    /// @return It.
    [[nodiscard]] bool multiple() const noexcept { return _multiple; }

    /// @brief Replaces the options. The highlight stays on its option, by key, while that is still listed; else it
    ///        goes to the first one. The first options to arrive highlight the first chosen one among them.
    /// @param options The options, in order.
    void setOptions(std::vector<SelectOption> options);

    /// @brief The options.
    /// @return Them, in the order given.
    [[nodiscard]] std::vector<SelectOption> const& options() const noexcept { return _options; }

    /// @brief Replaces the chosen keys.
    /// @param chosen The keys, in the order chosen; without `multiple`, at most one counts.
    void setChosen(std::vector<Key> chosen);

    /// @brief The chosen keys, whether or not the options have them.
    /// @return Them, in the order chosen.
    [[nodiscard]] std::vector<Key> const& chosen() const noexcept { return _chosen; }

    /// @brief Sets what is shown for chosen keys that the options of a `SelectSearch::Server` lack.
    /// @param labels One text for each chosen key, in their order; a missing or empty one says nothing.
    void setChosenLabels(std::vector<std::string> labels);

    /// @brief Whether the list needs more than a plain one: it is searched, several options can be chosen, or an
    ///        option has a group or a detail.
    /// @return It.
    [[nodiscard]] bool rich() const noexcept;

    /// @brief Starts a new opening: clears the search text and highlights the first chosen option that is listed, else
    ///        the first option.
    /// @return Whether the search text was not empty, so a server holds an answer to another text than the one shown.
    bool open();

    /// @brief Replaces the search text, and highlights the first option listed for it.
    /// @param searched The text.
    /// @return Whether it is another text than before.
    bool setSearched(std::string searched);

    /// @brief The search text.
    /// @return It.
    [[nodiscard]] std::string const& searched() const noexcept { return _searched; }

    /// @brief What the open list shows.
    /// @return The rows, in order.
    [[nodiscard]] std::vector<SelectRow> const& rows() const noexcept { return _rows; }

    /// @brief How many options the open list shows.
    /// @return The rows that are not headings.
    [[nodiscard]] std::size_t listed() const noexcept;

    /// @brief The highlighted row.
    /// @return Its index in `rows()`; none when no option is listed.
    [[nodiscard]] std::optional<std::size_t> highlighted() const noexcept { return _highlighted; }

    /// @brief Highlights a row, unless it is a heading or there is none.
    /// @param row Its index in `rows()`.
    void highlight(std::size_t row);

    /// @brief Moves the highlight; it stops at the ends.
    /// @param move The move.
    /// @param shown How many rows the list shows at once, which a page is counted from.
    void move(SelectMove move, std::size_t shown);

    /// @brief Highlights the next option whose label starts with @p letters, whatever their case, after the
    /// highlighted
    ///        one and then from the top: what a typed letter does in a list without a search line.
    /// @param letters The start of a label; an empty one does nothing.
    void jump(std::string_view letters);

    /// @brief Chooses a row's option as the user does: with `multiple` an option that is chosen no longer is and
    ///        another joins the end, and otherwise it is the one chosen.
    /// @param row Its index in `rows()`.
    /// @return Whether there is an option there; the caller then reports `chosen()`.
    bool choose(std::size_t row);

    /// @brief The place of a key among the chosen ones.
    /// @param key The key.
    /// @return 1 for the first; 0 for a key that is not chosen.
    [[nodiscard]] std::size_t placeOf(Key const& key) const;

    /// @brief What the closed field shows: the labels of the chosen options in the order chosen, separated by `, `. A
    ///        chosen key that the options lack shows, with `SelectSearch::Server`, the label it was last seen with or
    ///        else the one `setChosenLabels` gave; otherwise it shows nothing.
    /// @return The text; empty for none.
    [[nodiscard]] std::string shownText() const;

    /// @brief What a row says to assistive technology: a heading its group and how many options it has, an option its
    ///        label, its detail and its group, separated by `, `.
    /// @param row Its index in `rows()`.
    /// @return The text; empty when there is no such row.
    [[nodiscard]] std::string spoken(std::size_t row) const;

private:
    void list();
    void learnLabels();
    void highlightChosen();
    [[nodiscard]] std::optional<std::size_t> rowOf(Key const& key) const;
    [[nodiscard]] std::optional<std::size_t> firstOption() const;

    SelectSearch _search = SelectSearch::None;
    bool _multiple = false;
    std::vector<SelectOption> _options;
    std::vector<Key> _chosen;
    std::vector<std::string> _labels;     // given for `_chosen`, in its order
    std::map<Key, std::string> _learned;  // the labels the chosen keys were last seen with
    std::string _searched;
    std::vector<SelectRow> _rows;
    std::optional<std::size_t> _highlighted;
};

}  // namespace morph::ui
