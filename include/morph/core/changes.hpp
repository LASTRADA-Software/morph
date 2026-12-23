// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <algorithm>
#include <glaze/glaze.hpp>
#include <iterator>
#include <morph/util/json_write.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <typeindex>
#include <unordered_set>
#include <utility>
#include <vector>

#include "change_types.hpp"
#include "effects.hpp"

/// @file
/// Deriving an execute's changes from the action's declared effects and its result.

namespace morph::effects {

namespace detail {

/// The JSON tree a result is parsed into. It keeps integers exact, so a 64-bit key is copied as written.
using ResultJson = glz::generic_u64;

/// @brief Appends the key of one record value to @p out.
/// @param value A JSON value expected to be one record.
/// @param keyField The record's key member.
/// @param out Where to append the key's raw JSON.
inline void collectKey(ResultJson const& value, std::string_view keyField, std::vector<glz::raw_json>& out) {
    if (!value.is_object()) {
        return;
    }
    auto const& members = value.get_object();
    auto const* const key = members.find(keyField);
    if (key == members.end()) {
        return;
    }
    if (auto text = ::morph::json::write(key->second)) {
        out.emplace_back(std::move(*text));
    }
}

/// @brief Appends the keys of the records held at a value that the path has reached.
///
/// An object is one record when it has the key member holding a scalar, and otherwise a map, whose values hold records
/// the same ways: one, a list of them, or a further map.
/// @param value The value at the end of a path.
/// @param keyField The record's key member.
/// @param out Where to append.
// NOLINTNEXTLINE(misc-no-recursion): arrays and maps nest records to any depth, and the walk follows them.
inline void collectKeysAtLeaf(ResultJson const& value, std::string_view keyField, std::vector<glz::raw_json>& out) {
    if (value.is_array()) {
        for (auto const& element : value.get_array()) {
            collectKeysAtLeaf(element, keyField, out);
        }
    } else if (value.is_object()) {
        auto const& members = value.get_object();
        // A key is a scalar and a row an object or a list of them: an object whose member of the key's name holds
        // one of those is a map with an entry of that name, not a record.
        if (auto const key = members.find(keyField);
            key != members.end() && !key->second.is_object() && !key->second.is_array()) {
            collectKey(value, keyField, out);
        } else {
            for (auto const& [name, entry] : members) {
                collectKeysAtLeaf(entry, keyField, out);
            }
        }
    }
}

/// @brief Walks the remaining path segments from @p value, then collects the keys found there.
///
/// A vector or optional adds no segment, so an array is entered without consuming one. A map adds
/// none either, so an object is also searched through its values with the segment still unconsumed --
/// even when it has a member of that name, which in a map is just an entry whose key spells the
/// segment. A struct searched that way only over-notifies.
/// @param value The current value.
/// @param path The dot-joined member names; `""` is the value itself.
/// @param keyField The record's key member.
/// @param out Where to append.
// NOLINTNEXTLINE(misc-no-recursion): one call per path segment or nested array, bounded by the result's depth.
inline void collectKeysAtPath(ResultJson const& value, std::string_view path, std::string_view keyField,
                              std::vector<glz::raw_json>& out) {
    if (path.empty()) {
        collectKeysAtLeaf(value, keyField, out);
        return;
    }
    if (value.is_array()) {
        for (auto const& element : value.get_array()) {
            collectKeysAtPath(element, path, keyField, out);
        }
        return;
    }
    if (!value.is_object()) {
        return;
    }
    auto const dot = path.find('.');
    auto const segment = path.substr(0, dot);
    auto const rest = dot == std::string_view::npos ? std::string_view{} : path.substr(dot + 1);
    auto const& members = value.get_object();
    if (auto const* const next = members.find(segment); next != members.end()) {
        collectKeysAtPath(next->second, rest, keyField, out);
    }
    for (auto const& [name, entry] : members) {
        collectKeysAtPath(entry, path, keyField, out);
    }
}

/// @brief Drops the repeats from @p keys, in place, keeping each key's first occurrence and their order.
///
/// Linear in the keys: past a short list, each is looked up once in a set of the ones kept. A short list, the common
/// case of a change naming one row, is scanned instead, which allocates nothing. It stops once more than
/// `kMaxChangeKeys` distinct keys are found, since such a list is reported as the whole type and the rest need not be
/// looked at.
/// @param keys The keys, as raw JSON.
/// @return Whether at most `kMaxChangeKeys` distinct keys remain; when false, @p keys is left partly filtered.
[[nodiscard]] inline bool dropRepeatedKeys(std::vector<glz::raw_json>& keys) {
    // Up to this many keys, scanning the kept ones costs less than a set's allocations.
    constexpr std::size_t kScanLimit = 16;
    bool const useSet = keys.size() > kScanLimit;
    std::unordered_set<std::string_view> seen;
    if (useSet) {
        seen.reserve(std::min(keys.size(), kMaxChangeKeys + 1));
    }
    auto kept = keys.begin();
    std::size_t distinct = 0;
    for (auto key = keys.begin(); key != keys.end(); ++key) {
        bool const repeated =
            useSet ? seen.contains(key->str)
                   : std::any_of(keys.begin(), kept, [&](glz::raw_json const& have) { return have.str == key->str; });
        if (repeated) {
            continue;
        }
        if (distinct == kMaxChangeKeys) {
            return false;
        }
        if (kept != key) {
            *kept = std::move(*key);
        }
        if (useSet) {
            // The view is taken of the key in its kept place, which nothing writes again: a short string's characters
            // live inside the string object, so a view of the one moved from would dangle.
            seen.insert(kept->str);
        }
        ++kept;
        ++distinct;
    }
    keys.erase(kept, keys.end());
    return true;
}

/// @brief Adds a change for a record, merging with one already there.
///
/// A whole-type change absorbs keys, keys are not repeated, and a record left with more than `kMaxChangeKeys` keys is
/// reported as the whole type: it over-notifies, never misses.
/// @param changes The changes so far.
/// @param record The record's wire name.
/// @param keys The changed keys, or `nullopt` for the whole type.
inline void addRecordChange(Changes& changes, std::string const& record,
                            std::optional<std::vector<glz::raw_json>> keys) {
    auto entry = std::ranges::find(changes.records, record, &RecordChange::record);
    if (entry == changes.records.end()) {
        // The list it arrived in is filed as it is rather than copied into a new one.
        if (keys && !dropRepeatedKeys(*keys)) {
            keys.reset();
        }
        changes.records.push_back(RecordChange{.record = record, .keys = std::move(keys)});
        return;
    }
    if (!keys) {
        entry->keys.reset();
        return;
    }
    if (!entry->keys) {
        return;
    }
    entry->keys->insert(entry->keys->end(), std::make_move_iterator(keys->begin()),
                        std::make_move_iterator(keys->end()));
    if (!dropRepeatedKeys(*entry->keys)) {
        entry->keys.reset();
    }
}

/// @brief Adds a whole-type change for every record derived, directly or through others, from @p source.
/// @param resolved The resolved registries.
/// @param source A changed record's wire name.
/// @param changes Where to add.
inline void addDerivedChanges(Resolved const& resolved, std::string const& source, Changes& changes) {
    auto const* const root = resolved.recordNamed(source);
    if (root == nullptr) {
        return;
    }
    std::vector<std::type_index> reached{root->type};
    // A record is visited once, which also ends a walk over records that share a source.
    for (std::size_t next = 0; next < reached.size(); ++next) {
        // A copy, not a reference: the loop below appends to `reached`.
        auto const current = reached.at(next);
        for (auto const& candidate : resolved.records) {
            if (std::ranges::find(candidate.derivedFrom, current) == candidate.derivedFrom.end() ||
                std::ranges::find(reached, candidate.type) != reached.end()) {
                continue;
            }
            reached.push_back(candidate.type);
            addRecordChange(changes, candidate.name, std::nullopt);
        }
    }
}

/// @brief Adds the change an execute's instance makes, unless it is already there.
/// @param changes Where to add.
/// @param ranOn The instance the action ran on.
inline void addInstanceChange(Changes& changes, InstanceChange ranOn) {
    auto const same = [&](InstanceChange const& have) {
        return have.modelType == ranOn.modelType && have.instance == ranOn.instance && have.primary == ranOn.primary;
    };
    if (std::ranges::none_of(changes.instances, same)) {
        changes.instances.push_back(std::move(ranOn));
    }
}

/// @brief Adds the change an `updates<R>` effect makes: the keys of the `R` rows found in the result, and the keys
///        those rows had before, where the record names a member for them.
///
/// A result that does not parse, or a record without a key, cannot name rows: the whole type is reported,
/// which over-notifies but never misses.
/// @param resolved The resolved registries.
/// @param actionId The action's id.
/// @param record The updated record's wire name.
/// @param parsed The parsed result, or `nullptr` when it did not parse.
/// @param changes Where to add.
inline void addUpdatesChange(Resolved const& resolved, std::string_view actionId, std::string const& record,
                             ResultJson const* parsed, Changes& changes) {
    auto const* const info = resolved.recordNamed(record);
    if (parsed == nullptr || info == nullptr || !info->keyField) {
        addRecordChange(changes, record, std::nullopt);
        return;
    }
    std::vector<glz::raw_json> keys;
    for (auto const& held : resolved.recordsView(actionId)) {
        if (held.record != record) {
            continue;
        }
        for (auto const& path : held.paths) {
            collectKeysAtPath(*parsed, path, *info->keyField, keys);
            if (info->previousKeyField) {
                collectKeysAtPath(*parsed, path, *info->previousKeyField, keys);
            }
        }
    }
    addRecordChange(changes, record, std::move(keys));
}

/// @brief What `deriveChangesWith` asks for the instances a procedure acquired, for an action that is not one.
struct NoAcquired {
    /// @brief Adds nothing.
    /// @param model The model type a `changesInstanceOf` effect names.
    /// @param changes Where the instances would be added.
    void operator()(std::string_view model, Changes& changes) const {
        static_cast<void>(model);
        static_cast<void>(changes);
    }
};

/// @brief See `morph::effects::deriveChanges`, over given registries, with the instance built only when a
///        `changesInstance` effect reports it.
///
/// What an execute that declared no effect pays for asking: one lookup, and no allocation.
/// @tparam RanOn Callable returning the `InstanceChange` the action ran on.
/// @tparam Acquired Callable `(std::string_view model, Changes&)` adding the instances of `model` a procedure
///         acquired.
/// @param resolved The resolved registries.
/// @param actionId The action's id.
/// @param resultJson The action's result as JSON; empty when there is none, which reports each `updates<R>` as a
///        whole-type change.
/// @param ranOn Builds the instance the action ran on; called at most once.
/// @param acquired Adds a procedure's acquired instances of a model, for each `changesInstanceOf` effect.
/// @return The changes.
template <typename RanOn, typename Acquired = NoAcquired>
    requires std::is_invocable_r_v<InstanceChange, RanOn&>
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): an id, then a JSON document; swapped, no effects are found.
[[nodiscard]] Changes deriveChangesWith(Resolved const& resolved, std::string_view actionId,
                                        std::string_view resultJson, RanOn ranOn, Acquired acquired = {}) {
    Changes changes;
    auto const* const declared = resolved.effectsView(actionId);
    if (declared == nullptr) {
        return changes;
    }
    bool instanceAdded = false;
    // The result is parsed once, and only when an `updates` effect needs its rows.
    std::optional<ResultJson> parsed;
    bool parseTried = false;
    auto const parsedResult = [&]() -> ResultJson const* {
        if (!parseTried) {
            parseTried = true;
            ResultJson tree;
            if (!glz::read_json(tree, resultJson)) {
                parsed = std::move(tree);
            }
        }
        return parsed ? &*parsed : nullptr;
    };
    for (auto const& effect : *declared) {
        switch (effect.kind) {
            case Kind::None:
                break;
            case Kind::ChangesInstance:
                if (!instanceAdded) {
                    instanceAdded = true;
                    addInstanceChange(changes, ranOn());
                }
                break;
            case Kind::Changes:
                addRecordChange(changes, effect.record, std::nullopt);
                addDerivedChanges(resolved, effect.record, changes);
                break;
            case Kind::Updates:
                addUpdatesChange(resolved, actionId, effect.record, parsedResult(), changes);
                addDerivedChanges(resolved, effect.record, changes);
                break;
            case Kind::ChangesInstanceOf:
                acquired(std::string_view{effect.record}, changes);
                break;
            default:
                break;
        }
    }
    return changes;
}

/// @brief See `morph::effects::deriveChanges`, over given registries.
/// @param resolved The resolved registries.
/// @param actionId The action's id.
/// @param resultJson The action's result as JSON.
/// @param ranOn The instance the action ran on.
/// @return The changes.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): an id, then a JSON document; swapped, no effects are found.
[[nodiscard]] inline Changes deriveChangesFrom(Resolved const& resolved, std::string_view actionId,
                                               std::string_view resultJson, InstanceChange const& ranOn) {
    return deriveChangesWith(resolved, actionId, resultJson, [&ranOn] { return ranOn; });
}

/// @brief The whole-type changes of @p records, and of every record derived from them.
/// @param resolved The resolved registries.
/// @param records The changed records' wire names.
/// @return The changes.
[[nodiscard]] inline Changes wholeTypeChanges(Resolved const& resolved, std::vector<std::string> const& records) {
    Changes changes;
    for (auto const& record : records) {
        addRecordChange(changes, record, std::nullopt);
        addDerivedChanges(resolved, record, changes);
    }
    return changes;
}

}  // namespace detail

/// @brief The changes a successful execute made, from the action's declared effects and its result.
///
/// `updates<R>` gives the keys of the `R` rows found in the result, `changes<R>` the whole type, and both
/// also every record derived from `R`, directly or through others, as a whole-type change.
/// `changesInstance` gives @p ranOn. An action that declared nothing, or only `none`, gives no changes.
/// @param actionId The action's id.
/// @param resultJson The action's result as JSON.
/// @param ranOn The instance the action ran on.
/// @return The changes; empty for a reader.
/// @throws morph::model::EffectsRegistrationError when the registered configuration is invalid.
[[nodiscard]] inline Changes deriveChanges(std::string_view actionId, std::string_view resultJson,
                                           InstanceChange const& ranOn) {
    return detail::deriveChangesFrom(detail::resolved(), actionId, resultJson, ranOn);
}

}  // namespace morph::effects
