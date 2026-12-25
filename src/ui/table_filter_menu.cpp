// SPDX-License-Identifier: Apache-2.0

// The non-template definitions of <morph/ui/table_filter_menu.hpp>.

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <morph/core/callback_scope.hpp>
#include <morph/reactive/runtime.hpp>
#include <morph/reactive/scheduler.hpp>
#include <morph/reactive/signal.hpp>
#include <morph/render/locale_format.hpp>
#include <morph/table/data_source.hpp>
#include <morph/table/filter.hpp>
#include <morph/table/query.hpp>
#include <morph/ui/cell_format.hpp>
#include <morph/ui/expression.hpp>
#include <morph/ui/locale_table.hpp>
#include <morph/ui/table_config.hpp>
#include <morph/ui/table_filter_menu.hpp>
#include <morph/ui/table_rows.hpp>
#include <morph/ui/view.hpp>
#include <morph/util/datetime.hpp>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace morph::ui {

std::optional<std::size_t> groupFilterIndex(table::FilterSpec const& filters, FilterTarget const& target) {
    for (std::size_t at = 0; at < filters.groups.size(); ++at) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access): at < filters.groups.size() by the loop
        table::GroupFilter const& group = filters.groups[at];
        bool const same = target.formed ? group.group.empty() && group.columns == target.columns
                                        : !target.group.empty() && group.group == target.group;
        if (same) {
            return at;
        }
    }
    return std::nullopt;
}

bool FilterMenuState::operator==(FilterMenuState const& other) const {
    return open == other.open && opening == other.opening && search == other.search && list == other.list &&
           distinct == other.distinct && total == other.total && blanks == other.blanks && invalid == other.invalid &&
           partial == other.partial && listedOnce == other.listedOnce && ticks.ticked == other.ticks.ticked &&
           ticks.blanks == other.ticks.blanks && ticks.ops.size() == other.ticks.ops.size() &&
           std::ranges::equal(ticks.ops, other.ticks.ops,
                              [](TickOp const& lhs, TickOp const& rhs) {
                                  return lhs.search == rhs.search && lhs.operand == rhs.operand &&
                                         lhs.ticked == rhs.ticked;
                              }) &&
           dates == other.dates && conditions == other.conditions && matchCase == other.matchCase &&
           combine == other.combine && match == other.match && count == other.count && refusal == other.refusal &&
           unshown == other.unshown && target.column == other.target.column && target.group == other.target.group &&
           target.columns == other.target.columns;
}

}  // namespace morph::ui

namespace morph::ui::detail::filtermenu {

std::string folded(std::string_view text) { return table::CodePointCollator{}.fold(text); }

std::optional<std::int64_t> dayOf(std::string_view text) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access): text.size() >= 10 by the first clause
    if (text.size() < 10 || text[4] != '-' || text[7] != '-') {
        return std::nullopt;
    }
    int year = 0;
    unsigned month = 0;
    unsigned day = 0;
    if (!readNumber(text, 0, 4, year) || !readNumber(text, 5, 2, month) || !readNumber(text, 8, 2, day)) {
        return std::nullopt;
    }
    std::chrono::year_month_day const date{std::chrono::year{year}, std::chrono::month{month}, std::chrono::day{day}};
    if (!date.ok()) {
        return std::nullopt;
    }
    return std::chrono::sys_days{date}.time_since_epoch().count();
}

namespace {

constexpr std::int64_t kDaySeconds = 86'400;

// One end of a range, in seconds: an instant's, or for a day its first second, its last when it ends the range.
std::optional<std::int64_t> endOf(std::string_view text, bool last) {
    auto const day = dayOf(text);
    if (!day) {
        return std::nullopt;
    }
    if (text.size() == std::string_view{"YYYY-MM-DD"}.size()) {
        return (*day * kDaySeconds) + (last ? kDaySeconds - 1 : 0);
    }
    unsigned hour = 0;
    unsigned minute = 0;
    unsigned second = 0;
    if (text.size() != std::string_view{"YYYY-MM-DDTHH:MM:SSZ"}.size() || text.back() != 'Z' ||
        !readNumber(text, 11, 2, hour) || !readNumber(text, 14, 2, minute) || !readNumber(text, 17, 2, second)) {
        return std::nullopt;
    }
    return (*day * kDaySeconds) + (std::int64_t{hour} * 3600) + (std::int64_t{minute} * 60) + std::int64_t{second};
}

}  // namespace

std::optional<std::pair<std::int64_t, std::int64_t>> rangeOf(std::string_view operand) {
    std::size_t const cut = operand.find("..");
    if (cut == std::string_view::npos) {
        return std::nullopt;
    }
    auto const first = endOf(operand.substr(0, cut), false);
    auto const last = endOf(operand.substr(cut + 2), true);
    if (!first || !last) {
        return std::nullopt;
    }
    return std::pair{*first, *last};
}

std::string rangeText(std::int64_t first, std::int64_t last, bool dateTime) {
    auto const day = [](std::int64_t seconds) {
        return std::chrono::floor<std::chrono::days>(std::chrono::seconds{seconds}).count();
    };
    return dateTime ? table::detail::isoDateTime(first) + ".." + table::detail::isoDateTime(last)
                    : table::detail::isoDate(day(first)) + ".." + table::detail::isoDate(day(last));
}

std::pair<bool, bool> coverOf(std::span<std::string const> ranges, std::string const& bucket) {
    auto const range = rangeOf(bucket);
    bool covered = false;
    bool own = false;
    for (std::string const& ticked : ranges) {
        if (ticked == bucket) {
            covered = true;
            own = true;
            continue;
        }
        if (auto const held = rangeOf(ticked);
            held && range && held->first <= range->first && range->second <= held->second) {
            covered = true;
        }
    }
    return {covered, own};
}

std::optional<ConditionDraft> draftOf(table::FilterEntry const& entry) {
    if (::morph::ui::detail::operatorCount(entry) != 1) {
        return std::nullopt;
    }
    ConditionDraft draft;
    auto const take = [&](ConditionOp op, std::optional<std::string> const& operand) {
        if (operand) {
            draft.op = op;
            draft.operand = *operand;
        }
    };
    take(ConditionOp::Equals, entry.eq);
    take(ConditionOp::NotEquals, entry.ne);
    take(ConditionOp::Contains, entry.contains);
    take(ConditionOp::BeginsWith, entry.startsWith);
    take(ConditionOp::EndsWith, entry.endsWith);
    take(ConditionOp::Less, entry.lt);
    take(ConditionOp::LessOrEqual, entry.le);
    take(ConditionOp::Greater, entry.gt);
    take(ConditionOp::GreaterOrEqual, entry.ge);
    if (entry.between) {
        draft.op = ConditionOp::Between;
        draft.operand = std::get<0>(*entry.between);
        draft.second = std::get<1>(*entry.between);
    }
    if (entry.isEmpty == true) {
        draft.op = ConditionOp::IsEmpty;
    }
    if (entry.notEmpty == true) {
        draft.op = ConditionOp::IsNotEmpty;
    }
    return draft.op ? std::optional{draft} : std::nullopt;
}

namespace {

// A stored operand as the menu's field shows it. A stored number is canonical (a point, no grouping) and Apply reads
// the field as typed in the session's locale, so a number, and a measure's amount, is written in that locale.
// Text that is not a canonical number is left as it is.
std::string shownOperand(std::string const& operand, table::ColumnKind kind, render::NumericLocale const& numeric) {
    using table::ColumnKind;
    auto const number = [&numeric](std::string_view text) {
        std::string_view digits = text;
        if (digits.starts_with('-')) {
            digits.remove_prefix(1);
        }
        std::size_t const point = digits.find('.');
        std::string_view const whole = digits.substr(0, point);
        std::string_view const part = point == std::string_view::npos ? std::string_view{} : digits.substr(point + 1);
        auto const allDigits = [](std::string_view run) {
            return std::ranges::all_of(run, [](char letter) { return letter >= '0' && letter <= '9'; });
        };
        bool const canonical = !whole.empty() && allDigits(whole) && allDigits(part) &&
                               (point == std::string_view::npos || !part.empty());
        return canonical ? render::formatCanonicalNumber(text, numeric) : std::string{text};
    };
    switch (kind) {
        case ColumnKind::Integer:
        case ColumnKind::Key:
        case ColumnKind::Decimal:
        case ColumnKind::Quantity:
        case ColumnKind::Number:
            return number(operand);
        case ColumnKind::Measure: {
            std::size_t const space = operand.find(' ');
            return number(std::string_view{operand}.substr(0, space)) +
                   (space == std::string::npos ? std::string{} : operand.substr(space));
        }
        case ColumnKind::Text:
        case ColumnKind::Date:
        case ColumnKind::DateTime:
        case ColumnKind::Bool:
        case ColumnKind::Custom:
            return operand;
        default:
            break;
    }
    return operand;
}

// The conditions a stored filter's include entries are, as the menu shows them, for a column and a group alike:
// operands in the session's locale, the entries' combine, and "match case" on when an entry asks for it. False, and
// `next` untouched, when the entries are not conditions the menu can show.
bool readConditions(FilterMenuState& next, std::span<table::FilterEntry const> include, table::Combine combine,
                    table::ColumnKind kind, render::NumericLocale const& numeric) {
    auto drafts = draftsOf(include);
    if (!drafts) {
        return false;
    }
    for (ConditionDraft& draft : *drafts) {
        if (!draft.op || draft.operand.empty()) {
            continue;
        }
        draft.operand = shownOperand(draft.operand, kind, numeric);
        if (!draft.second.empty()) {
            draft.second = shownOperand(draft.second, kind, numeric);
        }
    }
    next.conditions = std::move(*drafts);
    next.combine = combine;
    next.matchCase =
        std::ranges::any_of(include, [](table::FilterEntry const& entry) { return entry.caseSensitive == true; });
    return true;
}

}  // namespace

}  // namespace morph::ui::detail::filtermenu

namespace morph::ui {

namespace {

// A stored measure's unit in the unit's own field, when it is one on offer and both operands name it.
void splitUnit(ConditionDraft& draft, std::vector<std::string> const& offered) {
    for (std::string const& unit : offered) {
        std::string const tail = " " + unit;
        if (!draft.operand.ends_with(tail) || !(draft.second.empty() || draft.second.ends_with(tail))) {
            continue;
        }
        draft.operand.resize(draft.operand.size() - tail.size());
        if (!draft.second.empty()) {
            draft.second.resize(draft.second.size() - tail.size());
        }
        draft.unit = unit;
        return;
    }
}

// The whole of `text` as a count into `out`; false for anything else in it.
[[nodiscard]] bool wholeCount(std::string_view text, std::int64_t& out) {
    auto const [end, error] = std::from_chars(std::to_address(text.begin()), std::to_address(text.end()), out);
    return error == std::errc{} && end == std::to_address(text.end());
}

}  // namespace

std::vector<std::string> mergeDateRanges(std::span<std::string const> ticked, bool dateTime) {
    std::vector<std::pair<std::int64_t, std::int64_t>> ranges;
    for (std::string const& operand : ticked) {
        if (auto const range = detail::filtermenu::rangeOf(operand)) {
            ranges.push_back(*range);
        }
    }
    std::ranges::sort(ranges);
    std::vector<std::pair<std::int64_t, std::int64_t>> merged;
    for (auto const& range : ranges) {
        if (!merged.empty() && range.first <= merged.back().second + 1) {
            merged.back().second = std::max(merged.back().second, range.second);
        } else {
            merged.push_back(range);
        }
    }
    std::vector<std::string> out;
    out.reserve(merged.size());
    for (auto const& [first, last] : merged) {
        out.push_back(detail::filtermenu::rangeText(first, last, dateTime));
    }
    return out;
}

ValueTicks ticksOfFilter(table::ColumnFilter const& filter) {
    bool const include = !filter.include.empty();
    auto const& side = include ? filter.include : filter.exclude;
    ValueTicks ticks{.ticked = !include, .ops = {}, .blanks = !include};
    for (table::FilterEntry const& entry : side) {
        if (entry.oneOf) {
            for (std::string const& member : *entry.oneOf) {
                ticks.ops.push_back(TickOp{.search = {}, .operand = member, .ticked = include});
            }
        }
        if (entry.isEmpty == true) {
            ticks.blanks = include;
        }
    }
    return ticks;
}

std::optional<std::array<ConditionDraft, 2>> draftsOf(std::span<table::FilterEntry const> entries) {
    if (entries.size() > 2) {
        return std::nullopt;
    }
    std::array<ConditionDraft, 2> out;
    for (std::size_t at = 0; at < entries.size(); ++at) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access): at < entries.size() by the loop
        auto draft = detail::filtermenu::draftOf(entries[at]);
        if (!draft) {
            return std::nullopt;
        }
        out.at(at) = std::move(*draft);
    }
    return out;
}

table::ColumnCount columnCountOf(GroupMatch match, std::int64_t n) {
    switch (match) {
        case GroupMatch::EveryColumn:
            return {.kind = table::ColumnCount::Kind::All, .n = 1};
        case GroupMatch::AtLeast:
            return {.kind = table::ColumnCount::Kind::AtLeast, .n = n};
        case GroupMatch::Exactly:
            return {.kind = table::ColumnCount::Kind::Exactly, .n = n};
        case GroupMatch::AnyColumn:
        case GroupMatch::Together:
        default:
            break;
    }
    return {.kind = table::ColumnCount::Kind::Any, .n = 1};
}

std::string_view matchLabel(GroupMatch match) {
    switch (match) {
        case GroupMatch::AnyColumn:
            return "in any column";
        case GroupMatch::EveryColumn:
            return "in every column";
        case GroupMatch::AtLeast:
            return "in at least N columns";
        case GroupMatch::Exactly:
            return "in exactly N columns";
        case GroupMatch::Together:
            return "all of them, each in a column";
        default:
            break;
    }
    return {};
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): one ordered setup sharing `next`.
void FilterMenu::open(FilterTarget target) {
    _searchTimer.cancel();
    _sendTimer.cancel();
    ++_serial;
    ++_applying;
    FilterMenuState next;
    next.open = true;
    next.opening = _state.peek().opening + 1;
    next.target = std::move(target);
    FilterTarget const& focus = next.target;
    bool const isGroup = focus.column.empty();
    table::ColumnKind const kind = focus.shown.info.kind;
    table::FilterSpec const filters = _host.filters ? _host.filters() : table::FilterSpec{};
    if (isGroup) {
        next.ticks.ticked = false;
        if (auto const index = groupFilterIndex(filters, focus)) {
            readGroup(next, filters.groups.at(*index));
        }
    } else if (auto const held = filters.columns.find(focus.column); held != filters.columns.end()) {
        if (classifyFilter(held->second, kind) == FilterPart::Values && valuesListed(next)) {
            if (dates(next)) {
                // The tree ticks what a filter keeps, and an instant is no bucket of it.
                next.unshown = !held->second.exclude.empty() ||
                               (kind == table::ColumnKind::DateTime &&
                                std::ranges::any_of(held->second.include, [](table::FilterEntry const& entry) {
                                    return entry.oneOf.has_value();
                                }));
                for (table::FilterEntry const& entry : held->second.include) {
                    if (entry.between) {
                        next.dates.push_back(std::get<0>(*entry.between) + ".." + std::get<1>(*entry.between));
                    }
                    // "Filter by this value" writes a day as `oneOf`: the tree shows it as the range of that day, so
                    // Apply keeps it rather than reading nothing ticked and erasing it.
                    if (entry.oneOf && kind == table::ColumnKind::Date) {
                        for (std::string const& day : *entry.oneOf) {
                            next.dates.push_back(std::format("{0}..{0}", day));
                        }
                    }
                    if (entry.isEmpty == true) {
                        next.ticks.blanks = true;
                    }
                }
            } else {
                next.ticks = ticksOfFilter(held->second);
            }
        } else {
            next.unshown = !held->second.exclude.empty() ||
                           !detail::filtermenu::readConditions(next, held->second.include, held->second.combine, kind,
                                                               format().numeric);
        }
    }
    // A date tree is include-only: no bucket starts ticked, and neither does "(Blanks)" unless the stored
    // filter ticks it.
    if (dates(next)) {
        next.ticks.ticked = false;
        next.ticks.blanks = next.ticks.blanks.value_or(false);
    }
    for (ConditionDraft& draft : next.conditions) {
        splitUnit(draft, focus.unitChoices);
        // A stored operand without a unit is a plain ratio: a unit chosen for it would be another condition.
        if (draft.unit.empty() && draft.operand.empty() && !focus.unitChoices.empty()) {
            draft.unit = focus.unitChoices.front();
        }
    }
    _state.set(std::move(next));
    if (_host.listing) {
        _host.listing(columnsOf(_state.peek().target));
    }
    if (valuesListed(_state.peek())) {
        load(false);
    }
}

void FilterMenu::close() {
    if (!_state.peek().open) {
        return;
    }
    _searchTimer.cancel();
    _sendTimer.cancel();
    ++_serial;
    ++_applying;
    _state.mutate([](FilterMenuState& state) {
        state.open = false;
        state.list.clear();
    });
    if (_host.listing) {
        _host.listing({});
    }
}

void FilterMenu::search(std::string text) {
    touch();
    _state.mutate([&](FilterMenuState& state) { state.search = std::move(text); });
    _searchTimer.cancel();
    later(_searchTimer, [this] { load(false); });
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): one tick, by the kind of row it lands on.
void FilterMenu::tick(std::size_t index, bool checked) {
    touch();
    ++_applying;
    _sendTimer.cancel();
    _state.mutate([&](FilterMenuState& state) {
        if (index >= state.list.size()) {
            return;
        }
        clearConditions(state);
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access): index < state.list.size() by the check above
        FilterListEntry const& entry = state.list[index];
        if (dates(state)) {
            std::erase(state.dates, entry.value.operand);
            if (!checked) {
                // A range that holds the bucket and more, as Apply merged it, keeps the rest: its days before
                // and after the bucket.
                auto const bucket = detail::filtermenu::rangeOf(entry.value.operand);
                bool const dateTime = state.target.shown.info.kind == table::ColumnKind::DateTime;
                std::vector<std::string> kept;
                for (std::string const& held : state.dates) {
                    auto const range = detail::filtermenu::rangeOf(held);
                    if (!bucket || !range || range->first > bucket->first || bucket->second > range->second) {
                        kept.push_back(held);
                        continue;
                    }
                    if (range->first < bucket->first) {
                        kept.push_back(detail::filtermenu::rangeText(range->first, bucket->first - 1, dateTime));
                    }
                    if (bucket->second < range->second) {
                        kept.push_back(detail::filtermenu::rangeText(bucket->second + 1, range->second, dateTime));
                    }
                }
                state.dates = std::move(kept);
            }
            if (checked) {
                // A ticked bucket covers those under it: their own ticks go.
                auto const range = detail::filtermenu::rangeOf(entry.value.operand);
                std::erase_if(state.dates, [&](std::string const& held) {
                    auto const inner = detail::filtermenu::rangeOf(held);
                    return range && inner && range->first <= inner->first && inner->second <= range->second;
                });
                state.dates.push_back(entry.value.operand);
            }
            return;
        }
        state.ticks.ops.push_back(TickOp{.search = {}, .operand = entry.value.operand, .ticked = checked});
        leaveTogether(state);
    });
}

void FilterMenu::tickAll(bool checked) {
    touch();
    ++_applying;
    _sendTimer.cancel();
    _state.mutate([&](FilterMenuState& state) {
        clearConditions(state);
        state.ticks.ops.push_back(TickOp{.search = state.search, .operand = std::nullopt, .ticked = checked});
        if (state.search.empty() && state.ticks.blanks) {
            state.ticks.blanks = checked;
        }
        leaveTogether(state);
    });
}

void FilterMenu::tickBlanks(bool checked) {
    touch();
    ++_applying;
    _sendTimer.cancel();
    _state.mutate([&](FilterMenuState& state) {
        clearConditions(state);
        state.ticks.blanks = checked;
    });
}

void FilterMenu::more() {
    touch();
    load(true);
}

void FilterMenu::openBucket(std::size_t index) {
    touch();
    FilterMenuState const& now = _state.peek();
    if (index >= now.list.size()) {
        return;
    }
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access): index < now.list.size() by the check above
    FilterListEntry const entry = now.list[index];
    if (entry.bucket != table::DateBucket::Year && entry.bucket != table::DateBucket::Month) {
        return;
    }
    if (entry.opened) {
        _state.mutate([&](FilterMenuState& state) {
            // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access): index < the list's size by the check above; the list is unchanged since
            state.list[index].opened = false;
            std::size_t end = index + 1;
            // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access): end < state.list.size() in the same condition
            while (end < state.list.size() && state.list[end].depth > entry.depth) {
                ++end;
            }
            state.list.erase(state.list.begin() + static_cast<std::ptrdiff_t>(index) + 1,
                             state.list.begin() + static_cast<std::ptrdiff_t>(end));
        });
        return;
    }
    table::DateBucket const bucket =
        entry.bucket == table::DateBucket::Year ? table::DateBucket::Month : table::DateBucket::Day;
    table::DistinctRequest request = requestOf(now);
    request.bucket = bucket;
    request.search = entry.value.text + "-";
    request.also.reset();
    request.offset = 0;
    std::uint64_t const serial = _serial;
    std::string const operand = entry.value.operand;
    ask(request, [this, serial, operand, bucket,
                  depth = entry.depth + 1](std::expected<table::DistinctValues, table::TableError> const& reply) {
        if (serial != _serial || !reply) {
            return;
        }
        _state.mutate([&](FilterMenuState& state) {
            auto const found = std::ranges::find_if(state.list, [&](FilterListEntry const& held) {
                return held.value.operand == operand && held.depth + 1 == depth;
            });
            if (found == state.list.end() || found->opened) {
                return;
            }
            found->opened = true;
            std::vector<FilterListEntry> children;
            for (table::DistinctValue const& value : reply->values) {
                children.push_back(FilterListEntry{.value = value, .bucket = bucket, .depth = depth, .opened = false});
            }
            state.list.insert(found + 1, children.begin(), children.end());
        });
    });
}

void FilterMenu::setMatch(GroupMatch match) {
    touch();
    ++_applying;
    _state.mutate([&](FilterMenuState& state) {
        state.match = match;
        state.unshown = false;
        state.refusal.clear();
    });
    if (hasConditions(_state.peek())) {
        scheduleSend();
    }
}

void FilterMenu::setCount(std::string text) {
    touch();
    ++_applying;
    _state.mutate([&](FilterMenuState& state) {
        state.count = std::move(text);
        state.unshown = false;
        state.refusal.clear();
    });
    if (hasConditions(_state.peek())) {
        scheduleSend();
    }
}

void FilterMenu::apply() {
    touch();
    ++_applying;
    FilterMenuState const& now = _state.peek();
    if (now.unshown) {
        _sendTimer.cancel();
        close();
        return;
    }
    if (hasConditions(now)) {
        _sendTimer.cancel();
        if (sendConditions()) {
            close();
        }
        return;
    }
    if (now.target.column.empty() && now.target.formed) {
        return;
    }
    if (dates(now)) {
        applyDates();
    } else if (now.target.column.empty()) {
        applyGroupValues();
    } else {
        applyValues();
    }
}

void FilterMenu::clearFilter() {
    touch();
    ++_applying;
    _sendTimer.cancel();
    FilterMenuState const& now = _state.peek();
    table::FilterSpec spec = _host.filters ? _host.filters() : table::FilterSpec{};
    if (now.target.column.empty()) {
        if (auto const index = groupFilterIndex(spec, now.target)) {
            spec.groups.erase(spec.groups.begin() + static_cast<std::ptrdiff_t>(*index));
        }
    } else {
        spec.columns.erase(now.target.column);
    }
    if (_host.apply) {
        static_cast<void>(_host.apply(std::move(spec)));
    }
    _state.mutate([this](FilterMenuState& state) {
        clearConditions(state);
        state.ticks = ValueTicks{
            .ticked = !dates(state) && !state.target.column.empty(),
            .ops = {},
            .blanks = state.blanks > 0 ? std::optional{!dates(state) && !state.target.column.empty()} : std::nullopt};
        state.dates.clear();
        state.refusal.clear();
        leaveTogether(state);
    });
}

std::vector<FilterListRow> FilterMenu::rows() const {
    FilterMenuState const& state = _state.get();
    std::vector<FilterListRow> out;
    if (!state.open) {
        return out;
    }
    std::vector<table::DistinctValue> values;
    values.reserve(state.list.size());
    for (FilterListEntry const& entry : state.list) {
        values.push_back(entry.value);
    }
    std::vector<std::string> const texts = distinctTexts(values, state.target.shown, format(), state.target.units);
    bool const tree = dates(state);
    std::string dimension;
    for (std::size_t at = 0; at < state.list.size(); ++at) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access): at < state.list.size() by the loop
        FilterListEntry const& entry = state.list[at];
        if (!entry.value.dimension.empty() && entry.value.dimension != dimension) {
            dimension = entry.value.dimension;
            out.push_back(FilterListRow{.kind = FilterListRow::Kind::Heading,
                                        .key = "heading:" + dimension,
                                        .id = dimension,
                                        .label = dimension});
        }
        FilterListRow row{
            .kind = FilterListRow::Kind::Value,
            .key = "value:" + std::to_string(at) + ":" + entry.value.operand,
            .id = std::to_string(at),
            .label = texts.at(at) + " (" + groupedCount(entry.value.count, format().numeric.groupSeparator) + ")",
            .checked = false,
            .enabled = true,
            .opens = tree && entry.bucket != table::DateBucket::Day,
            .index = at,
            .depth = entry.depth};
        if (tree) {
            // A bucket under a ticked bucket of the tree is ticked with it and cannot be toggled alone; one a
            // range covers that no listed bucket is (a stored or merged range) is ticked and can be unticked.
            auto const [covered, own] = detail::filtermenu::coverOf(state.dates, entry.value.operand);
            row.checked = covered;
            row.enabled = !covered || own || !underTicked(state, at);
        } else {
            row.checked = tickedNow(state, entry.value);
        }
        out.push_back(std::move(row));
    }
    return out;
}

bool FilterMenu::allTicked() const {
    FilterMenuState const& state = _state.get();
    return !state.list.empty() && std::ranges::all_of(state.list, [&](FilterListEntry const& entry) {
        return tickedNow(state, entry.value);
    });
}

bool FilterMenu::canApply() const {
    FilterMenuState const& state = _state.get();
    if (state.unshown || hasConditions(state) || dates(state)) {
        return true;
    }
    if (state.target.formed) {
        return false;
    }
    if (state.ticks.blanks == true ||
        std::ranges::any_of(state.list, [&](FilterListEntry const& entry) { return tickedNow(state, entry.value); })) {
        return true;
    }
    // No listed value is ticked; one the list does not show may be: every value is, after the last operation
    // that set them all, unless the list shows them all; and a "(Select all)" under a search since may tick
    // values past the page.
    auto const last = std::ranges::find_if(state.ticks.ops.rbegin(), state.ticks.ops.rend(),
                                           [](TickOp const& op) { return !op.operand && op.search.empty(); });
    bool const base = last == state.ticks.ops.rend() ? state.ticks.ticked : last->ticked;
    bool const unlisted = !state.search.empty() || state.total < 0 || std::cmp_less(state.list.size(), state.total);
    return (base && unlisted) ||
           std::any_of(state.ticks.ops.rbegin(), last, [](TickOp const& op) { return !op.operand && op.ticked; });
}

std::string FilterMenu::note() const {
    FilterMenuState const& state = _state.get();
    std::vector<std::string> lines;
    if (state.unshown) {
        lines.push_back(tableText::filterNotShown());
    }
    if (state.partial) {
        lines.push_back(tableText::mayGrow());
    }
    if (state.invalid > 0) {
        lines.push_back(
            tableText::unreadable(static_cast<std::size_t>(state.invalid), format().numeric.groupSeparator));
    }
    if (!state.refusal.empty()) {
        lines.push_back(state.refusal);
    }
    std::string out;
    for (std::string const& line : lines) {
        out += (out.empty() ? "" : "\n") + line;
    }
    return out;
}

bool FilterMenu::valuesListed(FilterMenuState const& state) {
    return !state.target.formed && state.target.listed && state.target.shown.info.kind != table::ColumnKind::Custom;
}

bool FilterMenu::dates(FilterMenuState const& state) {
    table::ColumnKind const kind = state.target.shown.info.kind;
    return !state.target.column.empty() && (kind == table::ColumnKind::Date || kind == table::ColumnKind::DateTime);
}

void FilterMenu::clearConditions(FilterMenuState& state) {
    state.unshown = false;
    for (ConditionDraft& draft : state.conditions) {
        std::string const unit = draft.unit;
        draft = ConditionDraft{};
        draft.unit = unit;
    }
    state.matchCase = false;
    state.combine = table::Combine::Any;
}

void FilterMenu::leaveTogether(FilterMenuState& state) const {
    if (state.match == GroupMatch::Together && std::ranges::count_if(state.list, [&](FilterListEntry const& listed) {
                                                   return tickedNow(state, listed.value);
                                               }) < 2) {
        state.match = GroupMatch::AnyColumn;
    }
}

bool FilterMenu::underTicked(FilterMenuState const& state, std::size_t index) {
    auto const inner = detail::filtermenu::rangeOf(state.list.at(index).value.operand);
    for (std::size_t at = 0; at < state.list.size(); ++at) {
        FilterListEntry const& above = state.list.at(at);
        auto const outer = detail::filtermenu::rangeOf(above.value.operand);
        if (at == index || above.depth >= state.list.at(index).depth || !outer || !inner ||
            outer->first > inner->first || inner->second > outer->second) {
            continue;
        }
        if (std::ranges::contains(state.dates, above.value.operand)) {
            return true;
        }
    }
    return false;
}

void FilterMenu::seek(table::DistinctRequest& request, FilterMenuState const& state, std::string const& search) const {
    request.search = search;
    request.also.reset();
    if (search.empty()) {
        return;
    }
    table::TableColumn const& shown = state.target.shown;
    std::vector<std::string> labelled;
    for (table::ValueLabel const& label : shown.display.labels) {
        if (detail::filtermenu::folded(label.text).contains(detail::filtermenu::folded(search))) {
            labelled.push_back(label.operand);
        }
    }
    if (!labelled.empty()) {
        request.also = std::move(labelled);
    }
    switch (shown.info.kind) {
        case table::ColumnKind::Integer:
        case table::ColumnKind::Decimal:
        case table::ColumnKind::Quantity:
        case table::ColumnKind::Measure:
        case table::ColumnKind::Number: {
            // The list shows a number as the locale writes it, and the rows' values are searched as they are.
            auto const replace = [&request](std::string_view from, std::string_view with) {
                for (std::size_t at = from.empty() ? std::string::npos : request.search.find(from);
                     at != std::string::npos; at = request.search.find(from, at + with.size())) {
                    request.search.replace(at, from.size(), with);
                }
            };
            render::NumericLocale const& numeric = format().numeric;
            if (numeric.decimalSeparator != ".") {
                replace(numeric.groupSeparator, "");
                replace(numeric.decimalSeparator, ".");
            } else if (numeric.groupSeparator != ".") {
                replace(numeric.groupSeparator, "");
            }
            replace(numeric.negativeSign == "-" ? std::string_view{} : numeric.negativeSign, "-");
            break;
        }
        case table::ColumnKind::Text:
        case table::ColumnKind::Key:
        case table::ColumnKind::Bool:
        case table::ColumnKind::Date:
        case table::ColumnKind::DateTime:
        case table::ColumnKind::Custom:
        default:  // -Wswitch-default; -Wswitch-enum still requires a case for every kind.
            break;
    }
}

bool FilterMenu::tickedNow(FilterMenuState const& state, table::DistinctValue const& value) const {
    bool ticked = state.ticks.ticked;
    for (TickOp const& op : state.ticks.ops) {
        if (op.operand) {
            if (*op.operand == value.operand) {
                ticked = op.ticked;
            }
        } else if (op.search.empty() || op.search == state.search) {
            ticked = op.ticked;
        } else {
            table::DistinctRequest found;
            seek(found, state, op.search);
            if (detail::filtermenu::folded(value.text).contains(detail::filtermenu::folded(found.search)) ||
                (found.also && std::ranges::contains(*found.also, value.operand))) {
                ticked = op.ticked;
            }
        }
    }
    return ticked;
}

void FilterMenu::readGroup(FilterMenuState& next, table::GroupFilter const& group) const {
    bool const values =
        !next.target.formed && group.exclude.empty() &&
        (group.mode == table::GroupMode::Together
             ? std::ranges::all_of(group.include,
                                   [](table::FilterEntry const& entry) {
                                       return entry.eq.has_value() && ::morph::ui::detail::operatorCount(entry) == 1;
                                   })
             : ::morph::ui::detail::valuesShape(group.include, next.target.shown.info.kind) &&
                   // "(Blanks)" ticked alone too: the conditions of these kinds offer no "is empty".
                   std::ranges::any_of(group.include, [&](table::FilterEntry const& entry) {
                       return entry.oneOf.has_value() ||
                              (entry.isEmpty == true && next.target.shown.info.kind != table::ColumnKind::Custom);
                   }));
    if (values) {
        for (table::FilterEntry const& entry : group.include) {
            if (entry.oneOf) {
                for (std::string const& member : *entry.oneOf) {
                    next.ticks.ops.push_back(TickOp{.search = {}, .operand = member, .ticked = true});
                }
            }
            if (entry.eq) {
                next.ticks.ops.push_back(TickOp{.search = {}, .operand = entry.eq, .ticked = true});
            }
            if (entry.isEmpty == true) {
                next.ticks.blanks = true;
            }
        }
    } else {
        next.unshown = !group.exclude.empty() ||
                       !detail::filtermenu::readConditions(next, group.include, group.combine,
                                                           next.target.shown.info.kind, format().numeric);
    }
    if (group.mode == table::GroupMode::Together) {
        next.match = GroupMatch::Together;
        return;
    }
    switch (group.match.kind) {
        case table::ColumnCount::Kind::Any:
            next.match = GroupMatch::AnyColumn;
            break;
        case table::ColumnCount::Kind::All:
            next.match = GroupMatch::EveryColumn;
            break;
        case table::ColumnCount::Kind::AtLeast:
            next.match = GroupMatch::AtLeast;
            next.count = std::to_string(group.match.n);
            break;
        case table::ColumnCount::Kind::Exactly:
            next.match = GroupMatch::Exactly;
            next.count = std::to_string(group.match.n);
            break;
        default:
            break;
    }
}

void FilterMenu::touch() const {
    if (_host.touch) {
        _host.touch();
    }
}

void FilterMenu::later(reactive::TimerHandle& timer, std::function<void()> fn) {
    if (_host.scheduler == nullptr || _host.debounce.count() <= 0) {
        fn();
        return;
    }
    timer = _host.scheduler->after(_host.debounce, _scope.token().guard(std::move(fn)));
}

void FilterMenu::scheduleSend() {
    _sendTimer.cancel();
    later(_sendTimer, [this] { static_cast<void>(sendConditions()); });
}

table::DistinctRequest FilterMenu::requestOf(FilterMenuState const& state) const {
    table::DistinctRequest request;
    if (state.target.column.empty()) {
        request.group = state.target.group;
    } else {
        request.column = state.target.column;
    }
    seek(request, state, state.search);
    request.bucket = dates(state) ? table::DateBucket::Year : table::DateBucket::Value;
    // The days of a date-time are those its cells show.
    if (dates(state) && state.target.shown.info.kind == table::ColumnKind::DateTime &&
        format().utcOffsetMinutes != 0) {
        request.utcOffsetMinutes = format().utcOffsetMinutes;
    }
    request.limit = _host.pageSize;
    return request;
}

void FilterMenu::ask(table::DistinctRequest request, std::function<void(Reply const&)> done) {
    TableRows* const rows = _host.rows ? _host.rows() : nullptr;
    if (rows == nullptr) {
        done(Reply{std::unexpected(table::TableError{
            .code = table::TableErrorCode::Unavailable, .column = {}, .message = "the table has no rows"})});
        return;
    }
    rows->distinctValues(std::move(request)).then(_scope, std::move(done));
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): the request and its reply share one edit.
void FilterMenu::load(bool next) {
    FilterMenuState const& now = _state.peek();
    if (!now.open || !valuesListed(now)) {
        return;
    }
    table::DistinctRequest request = requestOf(now);
    // Assigned, not cast: the count's type is the platform's difference type, which is `std::int64_t` on some
    // targets and a different 64-bit type on others.
    std::int64_t const listed =
        std::ranges::count_if(now.list, [](FilterListEntry const& entry) { return entry.depth == 0; });
    request.offset = next ? listed : 0;
    std::uint64_t const serial = ++_serial;
    bool const searched = !request.search.empty();
    ask(request, [this, serial, next, searched](Reply const& reply) {
        if (serial != _serial) {
            return;
        }
        _state.mutate([&](FilterMenuState& state) {
            state.listedOnce = true;
            if (!reply) {
                // Rows that list no values: the conditions alone show.
                if (reply.error().code == table::TableErrorCode::Unavailable) {
                    state.target.listed = false;
                }
                state.list.clear();
                return;
            }
            if (!next) {
                state.list.clear();
            }
            for (table::DistinctValue const& value : reply->values) {
                state.list.push_back(
                    FilterListEntry{.value = value,
                                    .bucket = dates(state) ? table::DateBucket::Year : table::DateBucket::Value,
                                    .depth = 0,
                                    .opened = false});
            }
            state.distinct = reply->distinct;
            if (!searched) {
                // A capped count is no total: Apply counts the values when it needs one.
                state.total = reply->distinctKind == table::TotalKind::Exact ? reply->distinct : -1;
            }
            state.blanks = reply->blanks;
            state.invalid = reply->invalid;
            state.partial = reply->partial;
            // "(Blanks)" is a box only while the column has empty cells; with none it is on no side.
            if (reply->blanks == 0 && !searched && !dates(state)) {
                state.ticks.blanks.reset();
            } else if (reply->blanks > 0 && !state.ticks.blanks) {
                state.ticks.blanks = !dates(state) && state.ticks.ticked;
            }
        });
    });
}  // NOLINT(clang-analyzer-cplusplus.NewDeleteLeaks): the function object owns the callable it heap-allocates for the capture.

void FilterMenu::pageAll(
    std::string search,
    std::function<void(std::expected<std::vector<table::DistinctValue>, std::string>, std::int64_t distinct)> done) {
    struct Paging {
        table::DistinctRequest request;
        std::vector<table::DistinctValue> values;
        std::function<void(std::expected<std::vector<table::DistinctValue>, std::string>, std::int64_t)> done;
    };
    auto const paging = std::make_shared<Paging>();
    paging->request = requestOf(_state.peek());
    seek(paging->request, _state.peek(), search);
    paging->request.limit = _host.maxLimit;
    paging->request.offset = 0;
    paging->done = std::move(done);
    auto const step = std::make_shared<std::function<void()>>();
    std::weak_ptr<std::function<void()>> const weakStep = step;
    *step = [this, paging, weakStep] {
        ask(paging->request, [paging, keep = weakStep.lock()](Reply const& reply) {
            if (!reply) {
                paging->done(std::unexpected(reply.error().message), 0);
                return;
            }
            paging->values.insert(paging->values.end(), reply->values.begin(), reply->values.end());
            paging->request.offset += static_cast<std::int64_t>(reply->values.size());
            bool const exact = reply->distinctKind == table::TotalKind::Exact;
            if (reply->values.empty() || (exact && paging->request.offset >= reply->distinct)) {
                // Past the cap the reply's count is no count: the values paged are.
                auto const counted = static_cast<std::int64_t>(paging->values.size());
                paging->done(std::move(paging->values), exact ? reply->distinct : counted);
                return;
            }
            if (keep) {
                (*keep)();
            }
        });
    };  // NOLINT(clang-analyzer-cplusplus.NewDeleteLeaks): the step is kept alive by its continuation.
    (*step)();
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): one case per kind of target
void FilterMenu::resolve(
    std::function<void(std::expected<std::pair<ResolvedTicks, std::int64_t>, std::string>)> const& done) {
    FilterMenuState const& now = _state.peek();
    auto const searches = std::make_shared<std::vector<std::string>>();
    for (TickOp const& op : now.ticks.ops) {
        if (!op.operand && !op.search.empty() && !std::ranges::contains(*searches, op.search)) {
            searches->push_back(op.search);
        }
    }
    auto reached = std::make_shared<std::map<std::string, std::vector<std::string>, std::less<>>>();
    auto const finish = [reached, ticks = now.ticks, done](std::int64_t distinct) {
        ResolvedTicks resolved = resolveTicks(ticks, [&](std::string const& search) { return reached->at(search); });
        done(std::pair{std::move(resolved), distinct});
    };
    auto const counted = [this, total = now.total, finish, done] {
        if (total >= 0) {
            finish(total);
            return;
        }
        table::DistinctRequest request = requestOf(_state.peek());
        request.search.clear();
        request.also.reset();
        request.offset = 0;
        request.limit = 1;
        ask(request, [this, finish, done](Reply const& reply) {
            if (!reply) {
                done(std::unexpected(reply.error().message));
                return;
            }
            if (reply->distinctKind != table::TotalKind::Exact) {
                pageAll({}, [finish, done](std::expected<std::vector<table::DistinctValue>, std::string> const& values,
                                           std::int64_t distinct) {
                    if (!values) {
                        done(std::unexpected(values.error()));
                        return;
                    }
                    finish(distinct);
                });
                return;
            }
            finish(reply->distinct);
        });
    };  // NOLINT(clang-analyzer-cplusplus.NewDeleteLeaks): the reply's continuations are owned by the host.
    auto const step = std::make_shared<std::function<void(std::size_t)>>();
    std::weak_ptr<std::function<void(std::size_t)>> const weakStep = step;
    *step = [this, searches, reached, counted, done, weakStep](std::size_t index) {
        if (index >= searches->size()) {
            counted();
            return;
        }
        pageAll(searches->at(index),
                [reached, searches, index, done, self = weakStep.lock()](
                    std::expected<std::vector<table::DistinctValue>, std::string> values, std::int64_t) {
                    if (!values) {
                        done(std::unexpected(values.error()));
                        return;
                    }
                    std::vector<std::string>& operands = (*reached)[searches->at(index)];
                    for (table::DistinctValue const& value : *values) {
                        operands.push_back(value.operand);
                    }
                    if (self) {
                        (*self)(index + 1);
                    }
                });
    };
    (*step)(0);
}

void FilterMenu::commit(table::FilterSpec spec) {
    if (_host.overBounds) {
        if (std::optional<std::string> why = _host.overBounds(spec)) {
            refuse(*std::move(why));
            return;
        }
    }
    bool const applied = _host.apply ? _host.apply(std::move(spec)) : false;
    if (applied) {
        refuse({});
        close();
    }
}

void FilterMenu::applyValues() {
    std::uint64_t const serial = _applying;
    resolve([this, serial](std::expected<std::pair<ResolvedTicks, std::int64_t>, std::string> const& resolved) {
        if (serial != _applying) {
            return;
        }
        if (!resolved) {
            refuse(resolved.error());
            return;
        }
        // A stored filter seeds ticks for its members, and one may name a value the column no longer lists
        // (another filter removed its rows). The plan counts the ticked values of the listed set, so such a
        // member is dropped first: against the list when it holds every value, else against every value paged.
        auto const& [seeded, distinct] = *resolved;
        FilterMenuState const& now = _state.peek();
        auto const listedOnly = [](ResolvedTicks ticks, auto const& values, auto const& operandOf) {
            std::set<std::string, std::less<>> listed;
            for (auto const& value : values) {
                listed.insert(operandOf(value));
            }
            std::erase_if(ticks.covered, [&listed](auto const& entry) { return !listed.contains(entry.first); });
            return ticks;
        };
        if (seeded.covered.empty()) {
            applyPlanned(seeded, distinct);
        } else if (now.search.empty() && std::cmp_equal(now.list.size(), distinct)) {
            applyPlanned(
                listedOnly(seeded, now.list, [](FilterListEntry const& entry) { return entry.value.operand; }),
                distinct);
        } else {
            pageAll({}, [this, serial, seeded, listedOnly](
                            std::expected<std::vector<table::DistinctValue>, std::string> const& values,
                            std::int64_t all) {
                if (serial != _applying) {
                    return;
                }
                if (!values) {
                    refuse(values.error());
                    return;
                }
                applyPlanned(
                    listedOnly(seeded, *values, [](table::DistinctValue const& value) { return value.operand; }), all);
            });
        }
    });
}

// The ticks, of the listed values only, against the count of those values: the filter Apply writes.
// NOLINTNEXTLINE(readability-function-cognitive-complexity): one plan-then-write sequence.
void FilterMenu::applyPlanned(ResolvedTicks const& ticks, std::int64_t distinct) {
    std::uint64_t const serial = _applying;
    ValueFilterPlan const plan = planValueFilter(distinct, ticks, _host.maxSetValues);
    std::string const column = _state.peek().target.column;
    using PlanSide = ValueFilterPlan::Side;
    if (plan.side == PlanSide::Disabled) {
        refuse(tableText::tooManyValues());
        return;
    }
    if (plan.side == PlanSide::Nothing) {
        return;
    }
    if (plan.side == PlanSide::All) {
        table::FilterSpec spec = _host.filters ? _host.filters() : table::FilterSpec{};
        spec.columns.erase(column);
        commit(std::move(spec));
        return;
    }
    bool const include = plan.side == PlanSide::Include;
    auto const write = [this, column, side = plan.side, blanks = ticks.blanks](std::vector<std::string> members) {
        table::FilterSpec spec = _host.filters ? _host.filters() : table::FilterSpec{};
        if (auto filter = valueFilter(side, std::move(members), blanks)) {
            spec.columns.insert_or_assign(column, std::move(*filter));
        } else {
            spec.columns.erase(column);
        }
        commit(std::move(spec));
    };
    if (!plan.needsComplement) {
        std::vector<std::string> members;
        for (auto const& [operand, ticked] : ticks.covered) {
            if (ticked == include) {
                members.push_back(operand);
            }
        }
        write(std::move(members));
        return;
    }
    // The side names values no operation reached: every value is paged to name them.
    pageAll({}, [this, serial, ticks, include, write](
                    std::expected<std::vector<table::DistinctValue>, std::string> const& values, std::int64_t) {
        if (serial != _applying) {
            return;
        }
        if (!values) {
            refuse(values.error());
            return;
        }
        std::vector<std::string> members;
        for (table::DistinctValue const& value : *values) {
            auto const held = ticks.covered.find(value.operand);
            bool const ticked = held != ticks.covered.end() ? held->second : ticks.ticked;
            if (ticked == include) {
                members.push_back(value.operand);
            }
        }
        write(std::move(members));
    });
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): one resolve-then-write sequence.
void FilterMenu::applyGroupValues() {
    std::uint64_t const serial = _applying;
    // NOLINTNEXTLINE(readability-function-cognitive-complexity): the reply's cases are one decision.
    resolve([this, serial](std::expected<std::pair<ResolvedTicks, std::int64_t>, std::string> const& resolved) {
        if (serial != _applying) {
            return;
        }
        if (!resolved) {
            refuse(resolved.error());
            return;
        }
        ResolvedTicks const& ticks = resolved->first;
        auto const write = [this, ticks](std::vector<std::string> ticked) {
            FilterMenuState const& now = _state.peek();
            std::int64_t count = -1;
            if (!wholeCount(now.count, count)) {
                count = -1;
            }
            if (ticked.size() > _host.maxSetValues) {
                refuse(tableText::tooManyValues());
                return;
            }
            auto filter = groupValueFilter(now.target.group, now.target.columns.size(), std::move(ticked),
                                           ticks.blanks, now.match, count);
            if (!filter) {
                refuse(std::move(filter.error()));
                return;
            }
            table::FilterSpec spec = _host.filters ? _host.filters() : table::FilterSpec{};
            if (auto const index = groupFilterIndex(spec, now.target)) {
                spec.groups.at(*index) = std::move(*filter);
            } else {
                spec.groups.push_back(std::move(*filter));
            }
            commit(std::move(spec));
        };
        if (!ticks.ticked) {
            std::vector<std::string> ticked;
            for (auto const& [operand, covered] : ticks.covered) {
                if (covered) {
                    ticked.push_back(operand);
                }
            }
            // In the order the list shows them.
            std::vector<std::string> ordered;
            for (FilterListEntry const& entry : _state.peek().list) {
                if (std::ranges::contains(ticked, entry.value.operand)) {
                    ordered.push_back(entry.value.operand);
                }
            }
            for (std::string const& operand : ticked) {
                if (!std::ranges::contains(ordered, operand)) {
                    ordered.push_back(operand);
                }
            }
            write(std::move(ordered));
            return;
        }
        pageAll({}, [this, serial, ticks, write](
                        std::expected<std::vector<table::DistinctValue>, std::string> const& values, std::int64_t) {
            if (serial != _applying) {
                return;
            }
            if (!values) {
                refuse(values.error());
                return;
            }
            std::vector<std::string> ticked;
            for (table::DistinctValue const& value : *values) {
                auto const held = ticks.covered.find(value.operand);
                if (held != ticks.covered.end() ? held->second : ticks.ticked) {
                    ticked.push_back(value.operand);
                }
            }
            write(std::move(ticked));
        });
    });
}

void FilterMenu::applyDates() {
    FilterMenuState const& now = _state.peek();
    bool const dateTime = now.target.shown.info.kind == table::ColumnKind::DateTime;
    std::vector<std::string> const ranges = mergeDateRanges(now.dates, dateTime);
    bool const blanks = now.ticks.blanks == true;
    table::FilterSpec spec = _host.filters ? _host.filters() : table::FilterSpec{};
    if (ranges.empty() && !blanks) {
        spec.columns.erase(now.target.column);
        commit(std::move(spec));
        return;
    }
    if (ranges.size() + (blanks ? 1U : 0U) > _host.maxEntries) {
        refuse(tableText::tooManyDates());
        return;
    }
    if (auto filter = valueFilter(ValueFilterPlan::Side::Include, ranges, now.ticks.blanks, ValueForm::Ranges)) {
        spec.columns.insert_or_assign(now.target.column, std::move(*filter));
    }
    commit(std::move(spec));
}

FormatContext const& FilterMenu::format() const {
    static FormatContext const plain;
    return _host.format ? _host.format() : plain;
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): reads both condition lines into one filter.
bool FilterMenu::sendConditions() {
    FilterMenuState const& now = _state.peek();
    if (!now.open || !hasConditions(now)) {
        return false;
    }
    FilterTarget const& target = now.target;
    table::ColumnKind const kind = target.shown.info.kind;
    LocaleFacts const locale{.tag = format().locale,
                             .numeric = format().numeric,
                             .currency = format().currency,
                             .datePattern = format().datePattern,
                             .dateTimePattern = format().dateTimePattern};
    std::vector<table::FilterEntry> entries;
    std::array<bool, 2> invalid{false, false};
    bool incomplete = false;
    for (std::size_t at = 0; at < now.conditions.size(); ++at) {
        ConditionDraft const& draft = now.conditions.at(at);
        if (!draft.op) {
            continue;
        }
        std::string operand;
        std::string second;
        if (detail::filtermenu::takesOperand(*draft.op)) {
            if (draft.operand.empty() || (*draft.op == ConditionOp::Between && draft.second.empty())) {
                incomplete = true;
                continue;
            }
            auto const read = canonicalOperand(draft.operand, kind, locale, target.unitList, draft.unit);
            std::optional<std::string> const upper =
                *draft.op == ConditionOp::Between
                    ? canonicalOperand(draft.second, kind, locale, target.unitList, draft.unit)
                    : std::optional<std::string>{std::string{}};
            if (!read || !upper) {
                invalid.at(at) = true;
                continue;
            }
            operand = *read;
            second = *upper;
        }
        entries.push_back(conditionEntry(*draft.op, std::move(operand), std::move(second),
                                         now.matchCase && kind == table::ColumnKind::Text));
    }
    _state.mutate([&](FilterMenuState& state) {
        for (std::size_t at = 0; at < state.conditions.size(); ++at) {
            state.conditions.at(at).invalid = invalid.at(at);
        }
    });
    if (incomplete || std::get<0>(invalid) || std::get<1>(invalid)) {
        return false;
    }
    table::FilterSpec spec = _host.filters ? _host.filters() : table::FilterSpec{};
    if (target.column.empty()) {
        std::int64_t count = 1;
        if (now.match == GroupMatch::AtLeast || now.match == GroupMatch::Exactly) {
            // As the ticked values are: an N that does not read, or that no row can answer, is not sent as another.
            std::int64_t const least = now.match == GroupMatch::AtLeast ? 1 : 0;
            auto const most = static_cast<std::int64_t>(target.columns.size());
            if (!wholeCount(now.count, count) || count < least || count > most) {
                refuse("N is " + std::to_string(least) + " to " + std::to_string(most));
                return false;
            }
        }
        auto const index = groupFilterIndex(spec, target);
        if (entries.empty()) {
            if (index) {
                spec.groups.erase(spec.groups.begin() + static_cast<std::ptrdiff_t>(*index));
            }
        } else {
            table::GroupFilter filter{.group = target.formed ? std::string{} : target.group,
                                      .columns = target.formed ? target.columns : std::vector<std::string>{},
                                      .mode = table::GroupMode::Columns,
                                      .match = columnCountOf(now.match, count),
                                      .combine = now.combine,
                                      .include = std::move(entries),
                                      .exclude = {}};
            if (index) {
                spec.groups.at(*index) = std::move(filter);
            } else {
                spec.groups.push_back(std::move(filter));
            }
        }
    } else if (entries.empty()) {
        spec.columns.erase(target.column);
    } else {
        spec.columns.insert_or_assign(
            target.column, table::ColumnFilter{.combine = now.combine, .include = std::move(entries), .exclude = {}});
    }
    if (_host.filters && spec == _host.filters()) {
        return true;
    }
    if (_host.overBounds) {
        if (std::optional<std::string> why = _host.overBounds(spec)) {
            refuse(*std::move(why));
            return false;
        }
    }
    return _host.apply ? _host.apply(std::move(spec)) : false;
}

}  // namespace morph::ui

namespace morph::ui::detail::filtermenu {

std::optional<time::Timestamp> instantOf(std::string_view text) {
    auto const day = dayOf(text);
    if (!day) {
        return std::nullopt;
    }
    std::chrono::sys_days const days{std::chrono::days{*day}};
    std::int64_t seconds = 0;
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access): text.size() >= 19 by the condition
    if (text.size() >= 19 && text[10] == 'T') {
        int hour = 0;
        int minute = 0;
        int second = 0;
        static_cast<void>(readNumber(text, 11, 2, hour));
        static_cast<void>(readNumber(text, 14, 2, minute));
        static_cast<void>(readNumber(text, 17, 2, second));
        seconds = (hour * 3600) + (minute * 60) + second;
    }
    return time::Timestamp{
        time::DateTime{std::chrono::sys_time<std::chrono::milliseconds>{days} + std::chrono::seconds{seconds}}};
}

std::string operandOfInstant(time::DateTime const& instant, bool dateTime) {
    // The second, or the day, the table's cells hold for the instant, so the operand names the cell it filters on.
    return dateTime ? table::detail::isoDateTime(ui::detail::timestampCell(instant, table::ColumnKind::DateTime))
                    : table::detail::isoDate(ui::detail::timestampCell(instant, table::ColumnKind::Date));
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): one line's controls, by condition kind.
Node conditionLine(FilterMenu& menu, std::size_t which, FilterTarget const& target) {
    table::ColumnKind const kind = target.shown.info.kind;
    std::string const position = std::to_string(which + 1);
    std::vector<SelectOption> options;
    for (ConditionOp const op : conditionOps(kind)) {
        std::string const label{conditionLabel(op, kind)};
        options.push_back(SelectOption{.key = Key{label}, .label = label});
    }
    Select ops{.options = options,
               .selected = [&menu, which, kind]() -> std::optional<Key> {
                   ConditionDraft const& draft = menu.state().conditions.at(which);
                   if (!draft.op) {
                       return std::nullopt;
                   }
                   return Key{std::string{conditionLabel(*draft.op, kind)}};
               },
               .onSelect =
                   [&menu, which, kind](Key const& key) {
                       std::string const* const label = std::get_if<std::string>(&key);
                       for (ConditionOp const op : conditionOps(kind)) {
                           if (label != nullptr && conditionLabel(op, kind) == *label) {
                               menu.setOp(which, op);
                           }
                       }
                   }};
    ops.label = std::string{"Condition"};
    ops.common.testId = "table_filter_op_" + position;
    auto const takes = [&menu, which] {
        ConditionDraft const& draft = menu.state().conditions.at(which);
        return draft.op && takesOperand(*draft.op);
    };
    auto const between = [&menu, which] { return menu.state().conditions.at(which).op == ConditionOp::Between; };
    auto const errors = [&menu, which] {
        return menu.state().conditions.at(which).invalid ? std::vector<std::string>{"Not a value of this column"}
                                                         : std::vector<std::string>{};
    };
    std::vector<Node> children{select(std::move(ops))};
    bool const dated = kind == table::ColumnKind::Date || kind == table::ColumnKind::DateTime;
    for (bool const upper : {false, true}) {
        std::string const testId = std::string{upper ? "table_filter_second_" : "table_filter_operand_"} + position;
        auto const text = [&menu, which, upper] {
            ConditionDraft const& draft = menu.state().conditions.at(which);
            return upper ? draft.second : draft.operand;
        };
        auto const set = [&menu, which, upper](std::string value) {
            if (upper) {
                menu.setSecond(which, std::move(value));
            } else {
                menu.setOperand(which, std::move(value));
            }
        };
        if (dated) {
            bool const dateTime = kind == table::ColumnKind::DateTime;
            DateTimeInput picker{
                .value = [text] { return instantOf(text()); },
                .onChange =
                    [set, dateTime](std::optional<time::Timestamp> const& picked) {
                        set(picked && picked->hasValue() ? operandOfInstant(**picked, dateTime) : std::string{});
                    },
                .mode = dateTime ? DateMode::DateTime : DateMode::Date};
            picker.common.testId = testId;
            picker.common.visible = upper ? Prop<bool>{between} : Prop<bool>{takes};
            picker.field.errors = errors;
            children.push_back(dateTimeInput(std::move(picker)));
        } else {
            TextInput input{.value = text, .onChange = set};
            input.common.testId = testId;
            input.common.visible = upper ? Prop<bool>{between} : Prop<bool>{takes};
            input.field.errors = errors;
            children.push_back(textInput(std::move(input)));
        }
    }
    if (kind == table::ColumnKind::Measure && !target.unitChoices.empty()) {
        std::vector<SelectOption> units;
        units.reserve(target.unitChoices.size());
        for (std::string const& unit : target.unitChoices) {
            units.push_back(SelectOption{.key = Key{unit}, .label = unit});
        }
        Select unit{.options = units,
                    .selected = [&menu, which]() -> std::optional<Key> {
                        std::string const& chosen = menu.state().conditions.at(which).unit;
                        return chosen.empty() ? std::nullopt : std::optional<Key>{Key{chosen}};
                    },
                    .onSelect =
                        [&menu, which](Key const& key) {
                            if (std::string const* const unitId = std::get_if<std::string>(&key)) {
                                menu.setUnit(which, *unitId);
                            }
                        }};
        unit.label = std::string{"Unit"};
        unit.common.testId = "table_filter_unit_" + position;
        children.push_back(select(std::move(unit)));
    }
    return ui::row(Row{.children = std::move(children), .gap = 1});
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): one widget per part the spec lists.
Node menuContent(FilterMenu& menu, FilterTarget const& target) {
    std::vector<Node> parts;
    table::ColumnKind const kind = target.shown.info.kind;
    bool const isGroup = target.column.empty();
    bool const tree = !isGroup && (kind == table::ColumnKind::Date || kind == table::ColumnKind::DateTime);
    bool const listed = !target.formed && target.listed && kind != table::ColumnKind::Custom;
    if (listed) {
        auto const shows = [&menu] { return FilterMenu::valuesListed(menu.state()); };
        if (!tree) {
            TextInput search{.value = [&menu] { return menu.state().search; },
                             .onChange = [&menu](std::string text) { menu.search(std::move(text)); },
                             .placeholder = std::string{"Search"}};
            search.label = std::string{"Search"};
            search.common.testId = "table_filter_search";
            search.common.visible = shows;
            parts.push_back(textInput(std::move(search)));
            Checkbox all{.label = std::string{"(Select all)"},
                         .checked = [&menu] { return menu.allTicked(); },
                         .onToggle = [&menu](bool checked) { menu.tickAll(checked); }};
            all.common.testId = "table_filter_all";
            all.common.visible = shows;
            parts.push_back(checkbox(std::move(all)));
        }
        Checkbox blanks{.label = std::string{"(Blanks)"},
                        .checked = [&menu] { return menu.state().ticks.blanks == true; },
                        .onToggle = [&menu](bool checked) { menu.tickBlanks(checked); }};
        blanks.common.testId = "table_filter_blanks";
        blanks.common.visible = [&menu] { return FilterMenu::valuesListed(menu.state()) && menu.state().blanks > 0; };
        parts.push_back(checkbox(std::move(blanks)));
        parts.push_back(forEach<FilterListRow>(
            [&menu] { return menu.rows(); }, [](FilterListRow const& row) -> Key { return Key{row.key}; },
            [&menu](reactive::Signal<FilterListRow> const& row) -> Node {
                FilterListRow const& first = row.peek();
                if (first.kind == FilterListRow::Kind::Heading) {
                    Text heading{.text = first.label, .role = TextRole::Muted};
                    heading.common.testId = "table_filter_heading_" + first.id;
                    return ui::text(std::move(heading));
                }
                std::size_t const index = first.index;
                Checkbox box{.label = [&row] { return row.get().label; },
                             .checked = [&row] { return row.get().checked; },
                             .onToggle = [&menu, index](bool checked) { menu.tick(index, checked); }};
                box.common.testId = "table_filter_value_" + first.id;
                box.common.enabled = [&row] { return row.get().enabled; };
                std::vector<Node> line;
                if (first.depth > 0) {
                    Spacer indent;
                    indent.common.layout.width = Sizing::fixed(static_cast<int>(2 * first.depth));
                    line.push_back(spacer(std::move(indent)));
                }
                line.push_back(checkbox(std::move(box)));
                if (first.opens) {
                    Button open{.label = std::string{"▸"}, .onClick = [&menu, index] { menu.openBucket(index); }};
                    open.common.testId = "table_filter_open_" + first.id;
                    line.push_back(button(std::move(open)));
                }
                return ui::row(Row{.children = std::move(line), .gap = 1});
            },
            Axis::Vertical, 0));
        Button more{.label = std::string{"More values"}, .onClick = [&menu] { menu.more(); }};
        more.common.testId = "table_filter_more";
        more.common.visible = [&menu] {
            FilterMenuState const& state = menu.state();
            auto const top =
                std::ranges::count_if(state.list, [](FilterListEntry const& entry) { return entry.depth == 0; });
            return FilterMenu::valuesListed(state) && top < state.distinct;
        };
        parts.push_back(button(std::move(more)));
    }
    Text note{.text = [&menu] { return menu.note(); }, .role = TextRole::Muted};
    note.common.testId = "table_filter_note";
    parts.push_back(ui::text(std::move(note)));
    if (!conditionOps(kind).empty()) {
        parts.push_back(conditionLine(menu, 0, target));
        Select combine{.options = std::vector<SelectOption>{{.key = Key{std::string{"and"}}, .label = "and"},
                                                            {.key = Key{std::string{"or"}}, .label = "or"}},
                       .selected =
                           [&menu] {
                               return std::optional<Key>{
                                   Key{std::string{menu.state().combine == table::Combine::All ? "and" : "or"}}};
                           },
                       .onSelect =
                           [&menu](Key const& key) {
                               std::string const* const name = std::get_if<std::string>(&key);
                               if (name != nullptr) {
                                   menu.setCombine(*name == "and" ? table::Combine::All : table::Combine::Any);
                               }
                           }};
        combine.label = std::string{"Join"};
        combine.common.testId = "table_filter_combine";
        parts.push_back(select(std::move(combine)));
        parts.push_back(conditionLine(menu, 1, target));
        if (kind == table::ColumnKind::Text) {
            Checkbox matchCase{.label = std::string{"match case"},
                               .checked = [&menu] { return menu.state().matchCase; },
                               .onToggle = [&menu](bool enabled) { menu.setMatchCase(enabled); }};
            matchCase.common.testId = "table_filter_case";
            parts.push_back(checkbox(std::move(matchCase)));
        }
    }
    if (isGroup) {
        std::size_t const columns = target.columns.size();
        bool const formed = target.formed;
        Select match{
            .options =
                [&menu, columns, formed] {
                    std::vector<SelectOption> out;
                    for (GroupMatch const choice :
                         {GroupMatch::AnyColumn, GroupMatch::EveryColumn, GroupMatch::AtLeast, GroupMatch::Exactly}) {
                        out.push_back(SelectOption{.key = Key{std::string{matchLabel(choice)}},
                                                   .label = std::string{matchLabel(choice)}});
                    }
                    // "all of them, each in a column" takes ticked values: 2 to k of them.
                    std::size_t ticked = 0;
                    for (FilterListRow const& row : menu.rows()) {
                        ticked += row.kind == FilterListRow::Kind::Value && row.checked ? 1U : 0U;
                    }
                    if (!formed && ticked >= 2 && ticked <= columns) {
                        std::string const label{matchLabel(GroupMatch::Together)};
                        out.push_back(SelectOption{.key = Key{label}, .label = label});
                    }
                    return out;
                },
            .selected = [&menu] { return std::optional<Key>{Key{std::string{matchLabel(menu.state().match)}}}; },
            .onSelect =
                [&menu](Key const& key) {
                    std::string const* const label = std::get_if<std::string>(&key);
                    for (GroupMatch const choice : {GroupMatch::AnyColumn, GroupMatch::EveryColumn,
                                                    GroupMatch::AtLeast, GroupMatch::Exactly, GroupMatch::Together}) {
                        if (label != nullptr && matchLabel(choice) == *label) {
                            menu.setMatch(choice);
                        }
                    }
                }};
        match.label = std::string{"Match"};
        match.common.testId = "table_filter_match";
        parts.push_back(select(std::move(match)));
        TextInput count{.value = [&menu] { return menu.state().count; },
                        .onChange = [&menu](std::string text) { menu.setCount(std::move(text)); }};
        count.label = std::string{"N"};
        count.common.testId = "table_filter_count";
        count.common.visible = [&menu] {
            GroupMatch const line = menu.state().match;
            return line == GroupMatch::AtLeast || line == GroupMatch::Exactly;
        };
        parts.push_back(textInput(std::move(count)));
    }
    Button apply{
        .label = std::string{"Apply"}, .emphasis = ButtonEmphasis::Primary, .onClick = [&menu] { menu.apply(); }};
    apply.common.testId = "table_filter_apply";
    apply.common.enabled = [&menu] { return menu.canApply(); };
    Button clear{.label = std::string{"Clear filter"}, .onClick = [&menu] { menu.clearFilter(); }};
    clear.common.testId = "table_filter_clear";
    parts.push_back(ui::row(Row{.children = {button(std::move(apply)), button(std::move(clear))}, .gap = 1}));
    return ui::column(Column{.children = std::move(parts), .gap = 1});
}

}  // namespace morph::ui::detail::filtermenu

namespace morph::ui {

Node filterMenuDialog(FilterMenu& menu) {
    Node const content = forEach<std::uint64_t>(
        [&menu] {
            FilterMenuState const& state = menu.state();
            return state.open ? std::vector<std::uint64_t>{state.opening} : std::vector<std::uint64_t>{};
        },
        [](std::uint64_t const& opening) -> Key { return Key{static_cast<std::int64_t>(opening)}; },
        [&menu](reactive::Signal<std::uint64_t> const& opening) {
            static_cast<void>(opening);
            FilterTarget const target = menu.state().target;
            return detail::filtermenu::menuContent(menu, target);
        },
        Axis::Vertical, 0);
    Dialog dialog{.open = [&menu] { return menu.state().open; },
                  .title = [&menu] { return menu.state().target.label; },
                  .child = content,
                  .onDismiss = [&menu] { menu.close(); }};
    dialog.common.testId = "table_filter";
    return ui::dialog(std::move(dialog));
}

}  // namespace morph::ui
