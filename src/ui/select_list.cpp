// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <iterator>
#include <map>
#include <morph/table/data_source.hpp>
#include <morph/ui/select_list.hpp>
#include <utility>

namespace morph::ui {

namespace {

/// @brief The places where the folded @p text contains the folded @p searched. Folding keeps every letter's length,
///        so a place in the folded text is the same place in the text.
[[nodiscard]] std::vector<TextMatch> foldedMatches(std::string_view text, std::string const& searched) {
    std::vector<TextMatch> found;
    if (searched.empty()) {
        return found;
    }
    std::string const folded = table::CodePointCollator{}.fold(text);
    for (std::size_t at = folded.find(searched); at != std::string::npos;
         at = folded.find(searched, at + searched.size())) {
        found.push_back(TextMatch{.begin = at, .size = searched.size()});
    }
    return found;
}

}  // namespace

std::vector<TextMatch> matchesIn(std::string_view text, std::string_view searched) {
    return foldedMatches(text, table::CodePointCollator{}.fold(searched));
}

std::vector<SelectRow> selectRows(std::vector<SelectOption> const& options, SelectSearch search,
                                  std::string_view searched) {
    std::string const folded = table::CodePointCollator{}.fold(searched);
    bool const filters = search == SelectSearch::Client && !folded.empty();
    // The rows of each group, the options without one first; `places` finds a group's.
    std::vector<std::vector<SelectRow>> groups(1);
    std::map<std::string_view, std::size_t> places{{std::string_view{}, 0}};
    for (std::size_t index = 0; index < options.size(); ++index) {
        SelectOption const& option = options.at(index);
        // A group keeps the place of its first option, listed or not, so searching does not move the groups.
        auto const [place, added] = places.try_emplace(option.group, groups.size());
        if (added) {
            groups.emplace_back();
        }
        SelectRow row{.option = index,
                      .labelMatches = foldedMatches(option.label, folded),
                      .detailMatches = foldedMatches(option.detail, folded)};
        if (!filters || !row.labelMatches.empty() || !row.detailMatches.empty()) {
            groups.at(place->second).push_back(std::move(row));
        }
    }
    std::vector<SelectRow> rows;
    rows.reserve(options.size() + groups.size());
    for (std::size_t index = 0; index < groups.size(); ++index) {
        std::vector<SelectRow>& group = groups.at(index);
        if (index > 0 && !group.empty()) {
            rows.push_back(SelectRow{.heading = true, .option = group.front().option, .count = group.size()});
        }
        std::ranges::move(group, std::back_inserter(rows));
    }
    return rows;
}

void SelectList::setSearch(SelectSearch search) {
    _search = search;
    list();
}

void SelectList::setOptions(std::vector<SelectOption> options) {
    std::optional<Key> const highlighted =
        _highlighted ? std::optional{_options.at(_rows.at(*_highlighted).option).key} : std::nullopt;
    _options = std::move(options);
    learnLabels();
    list();
    if (highlighted) {
        if (auto const row = rowOf(*highlighted)) {
            _highlighted = row;
        }
    } else {
        highlightChosen();
    }
}

void SelectList::setChosen(std::vector<Key> chosen) {
    _chosen = std::move(chosen);
    learnLabels();
}

void SelectList::setChosenLabels(std::vector<std::string> labels) { _labels = std::move(labels); }

bool SelectList::rich() const noexcept {
    return _multiple || _search != SelectSearch::None || std::ranges::any_of(_options, [](SelectOption const& option) {
               return !option.group.empty() || !option.detail.empty();
           });
}

bool SelectList::open() {
    bool const searched = !_searched.empty();
    _searched.clear();
    list();
    highlightChosen();
    return searched;
}

bool SelectList::setSearched(std::string searched) {
    if (searched == _searched) {
        return false;
    }
    _searched = std::move(searched);
    list();
    return true;
}

std::size_t SelectList::listed() const noexcept {
    return static_cast<std::size_t>(std::ranges::count(_rows, false, &SelectRow::heading));
}

void SelectList::highlight(std::size_t row) {
    if (row < _rows.size() && !_rows.at(row).heading) {
        _highlighted = row;
    }
}

void SelectList::move(SelectMove move, std::size_t shown) {
    if (!_highlighted) {
        return;
    }
    std::size_t const last = _rows.size() - 1;
    std::size_t const page = shown > 1 ? shown - 1 : 1;
    std::size_t target = *_highlighted;
    bool upward = false;
    switch (move) {
        case SelectMove::Up:
            upward = true;
            target = target > 0 ? target - 1 : 0;
            break;
        case SelectMove::Down:
            target = std::min(target + 1, last);
            break;
        case SelectMove::PageUp:
            upward = true;
            target = target > page ? target - page : 0;
            break;
        case SelectMove::PageDown:
            target = std::min(target + page, last);
            break;
        case SelectMove::First:
            target = 0;
            break;
        case SelectMove::Last:
            target = last;
            break;
        default:  // only for -Wswitch-default: every enumerator has its case
            break;
    }
    // A heading is passed over the way the move goes. One is always followed by an option, so only a move up can end
    // at the top on a heading, which then goes to the option below it.
    while (_rows.at(target).heading) {
        if (upward && target == 0) {
            upward = false;
        }
        target = upward ? target - 1 : target + 1;
    }
    _highlighted = target;
}

void SelectList::jump(std::string_view letters) {
    if (letters.empty() || !_highlighted) {
        return;
    }
    std::string const start = table::CodePointCollator{}.fold(letters);
    for (std::size_t step = 1; step <= _rows.size(); ++step) {
        std::size_t const row = (*_highlighted + step) % _rows.size();
        if (!_rows.at(row).heading &&
            table::CodePointCollator{}.fold(_options.at(_rows.at(row).option).label).starts_with(start)) {
            _highlighted = row;
            return;
        }
    }
}

bool SelectList::choose(std::size_t row) {
    if (row >= _rows.size() || _rows.at(row).heading) {
        return false;
    }
    _highlighted = row;
    Key const key = _options.at(_rows.at(row).option).key;
    _labels.resize(_chosen.size());
    if (!_multiple) {
        _chosen.assign(1, key);
        _labels.clear();
    } else if (auto const found = std::ranges::find(_chosen, key); found != _chosen.end()) {
        _labels.erase(_labels.begin() + std::distance(_chosen.begin(), found));
        _chosen.erase(found);
    } else {
        _chosen.push_back(key);
        _labels.emplace_back();
    }
    learnLabels();
    return true;
}

std::size_t SelectList::placeOf(Key const& key) const {
    auto const found = std::ranges::find(_chosen, key);
    return found == _chosen.end() ? 0 : static_cast<std::size_t>(std::distance(_chosen.begin(), found)) + 1;
}

std::string SelectList::shownText() const {
    std::string shown;
    std::size_t const count = _multiple ? _chosen.size() : std::min<std::size_t>(_chosen.size(), 1);
    for (std::size_t index = 0; index < count; ++index) {
        Key const& key = _chosen.at(index);
        std::string label;
        if (auto const option = std::ranges::find(_options, key, &SelectOption::key); option != _options.end()) {
            label = option->label;
        } else if (_search == SelectSearch::Server) {
            if (auto const learned = _learned.find(key); learned != _learned.end()) {
                label = learned->second;
            } else if (index < _labels.size()) {
                label = _labels.at(index);
            }
        }
        if (!label.empty()) {
            shown += shown.empty() ? label : ", " + label;
        }
    }
    return shown;
}

std::string SelectList::spoken(std::size_t row) const {
    if (row >= _rows.size()) {
        return {};
    }
    SelectRow const& shown = _rows.at(row);
    SelectOption const& option = _options.at(shown.option);
    if (shown.heading) {
        return option.group + ", " + std::to_string(shown.count);
    }
    std::string text = option.label;
    for (std::string const& part : {option.detail, option.group}) {
        if (!part.empty()) {
            text += ", " + part;
        }
    }
    return text;
}

void SelectList::highlightChosen() {
    for (Key const& key : _chosen) {
        if (auto const row = rowOf(key)) {
            _highlighted = row;
            return;
        }
    }
}

void SelectList::list() {
    _rows = selectRows(_options, _search, _searched);
    _highlighted = firstOption();
}

// The label of each chosen key, from the options while they have it, else as it was; a key no longer chosen is
// forgotten.
void SelectList::learnLabels() {
    std::map<Key, std::string> learned;
    for (Key const& key : _chosen) {
        if (auto const option = std::ranges::find(_options, key, &SelectOption::key); option != _options.end()) {
            learned.insert_or_assign(key, option->label);
        } else if (auto const known = _learned.find(key); known != _learned.end()) {
            learned.insert_or_assign(key, known->second);
        }
    }
    _learned = std::move(learned);
}

std::optional<std::size_t> SelectList::rowOf(Key const& key) const {
    auto const found = std::ranges::find_if(
        _rows, [&](SelectRow const& row) { return !row.heading && _options.at(row.option).key == key; });
    return found == _rows.end() ? std::nullopt
                                : std::optional{static_cast<std::size_t>(std::distance(_rows.begin(), found))};
}

std::optional<std::size_t> SelectList::firstOption() const {
    auto const found = std::ranges::find(_rows, false, &SelectRow::heading);
    return found == _rows.end() ? std::nullopt
                                : std::optional{static_cast<std::size_t>(std::distance(_rows.begin(), found))};
}

}  // namespace morph::ui
