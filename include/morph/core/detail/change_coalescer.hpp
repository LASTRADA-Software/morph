// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../change_types.hpp"
#include "../wire.hpp"

/// @file
/// @brief What `RemoteServer` has queued for one connection's next `changes`
///        event.

namespace morph::backend::detail {

/// @brief The queue size at which `RemoteServer` sends a connection's queued
///        changes without waiting for its coalescing window to close.
///
/// Counted as `ChangeCoalescer::keyCount()` counts. It bounds how much one event
/// carries, so a burst of keyed writes is sent in pieces a client can refetch
/// for, rather than held until one body nears `effects::kMaxChangeKeys`.
inline constexpr std::size_t kCoalesceKeyLimit = 256;

/// @brief One fan-out's body for every recipient sent the same topics, merged
///        once, and the `changes` event that carries it, encoded once per
///        body form in use among its recipients.
///
/// Its body is what `ChangeCoalescer::take` returns after the same topics are
/// queued on an empty queue, so a connection whose queue holds only this
/// share is sent exactly what queueing the topics would send it. Not
/// synchronised: `RemoteServer` reads and fills it on its strand.
struct SharedChanges {
    /// @brief The merged body.
    ::morph::wire::ChangesBody body;
    /// @brief `ChangeCoalescer::keyCount()` of a queue holding only `body`.
    std::size_t keyCount{0};
    /// @brief The encoded event in each body form, indexed by `wire::BodyForm`:
    ///        each filled by the first recipient taking that form whose queue
    ///        is sent, so a fan-out is encoded at most once per form.
    std::array<std::optional<std::string>, 2> events;
};

/// @brief The changes queued for one connection, merged into the body of its
///        next `changes` event.
///
/// - **Records are merged per type.** Keys are appended in arrival order, each
///   key text once.
/// - **A whole-type change absorbs keys.** A record queued without keys (a
///   `changes` effect, or a type whose keys were stripped for this recipient)
///   stays whole-type: the keys queued before it are discarded and the keys
///   queued after it are ignored. A merge never adds keys to a whole-type entry,
///   so a recipient that was sent no keys for a record is sent none.
/// - **Never more than `effects::kMaxChangeKeys` keys in one record.** A record
///   whose merged keys would exceed it becomes whole-type, which over-notifies
///   but never misses, and which the client's reader would otherwise refuse.
/// - **Instance topics are deduplicated** on `{modelType, primary, instance}`.
/// - **A share is held, not copied.** A `SharedChanges` queued on an empty
///   queue is kept as it is, so recipients sent the same topics hold one body
///   and one encoded event; anything queued after it merges it first.
///
/// Not synchronised: `RemoteServer` keeps one per connection on its strand.
class ChangeCoalescer {
public:
    /// @brief Queues what one execute changed.
    /// @param changes The changes to merge into the queue.
    void add(::morph::effects::Changes const& changes) {
        unshare();
        for (auto const& change : changes.records) {
            addRecord(change);
        }
        for (auto const& change : changes.instances) {
            addInstance(change.modelType, change.primary, change.instance);
        }
    }

    /// @brief Queues one recipient's share of a fan-out, already narrowed for it.
    /// @param body The topics this connection is to be sent.
    void add(::morph::wire::ChangesBody const& body) {
        unshare();
        for (auto const& change : body.records) {
            addRecord(change);
        }
        for (auto const& topic : body.instances) {
            addInstance(topic.modelType, topic.primary, topic.instance);
        }
    }

    /// @brief Queues one record change of a fan-out, read in place.
    /// @param change   The change.
    /// @param withKeys False to queue it as a whole-type change, as for a
    ///        recipient its keys are hidden from.
    void add(::morph::effects::RecordChange const& change, bool withKeys) {
        unshare();
        addRecord(change, withKeys);
    }

    /// @brief Queues one instance topic of a fan-out, read in place.
    /// @param topic The topic.
    void add(::morph::wire::InstanceTopic const& topic) {
        unshare();
        addInstance(topic.modelType, topic.primary, topic.instance);
    }

    /// @brief Queues a share several recipients of one fan-out are sent.
    ///
    /// An empty queue holds the share itself, so its body and its encoded
    /// event are not copied for this connection. A queue holding anything
    /// already merges the share's body as `add(body)` would.
    /// @param shared The share; not null.
    void add(std::shared_ptr<SharedChanges> shared) {
        if (empty()) {
            _keyCount = shared->keyCount;
            _shared = std::move(shared);
            return;
        }
        add(shared->body);
    }

    /// @brief Hands what is queued over as a share, and empties the queue.
    /// @return The merged body with its key count, and no event yet.
    [[nodiscard]] std::shared_ptr<SharedChanges> share() {
        if (_shared) {
            _keyCount = 0;
            return std::exchange(_shared, nullptr);
        }
        auto shared = std::make_shared<SharedChanges>();
        shared->keyCount = _keyCount;
        shared->body = take();
        return shared;
    }

    /// @brief Hands over the share the queue holds when that is all it holds,
    ///        and empties the queue.
    /// @return The share, or null when the queue holds anything else, or
    ///         nothing.
    [[nodiscard]] std::shared_ptr<SharedChanges> takeShared() {
        if (!_shared) {
            return nullptr;
        }
        _keyCount = 0;
        return std::exchange(_shared, nullptr);
    }

    /// @brief How much is queued: one per key, plus one per whole-type record
    ///        and one per instance topic.
    ///
    /// A topic without keys is counted, so the count bounds the topics of the
    /// next event as well as its keys.
    /// @return The count `kCoalesceKeyLimit` is compared with.
    [[nodiscard]] std::size_t keyCount() const { return _keyCount; }

    /// @brief Whether nothing is queued.
    /// @return `true` when `take()` would return an empty body.
    [[nodiscard]] bool empty() const { return !_shared && _records.empty() && _instances.empty(); }

    /// @brief Hands over the merged body and empties the queue.
    /// @return Every queued record, in the order its type was first queued, and
    ///         every distinct instance topic, in the order first queued.
    [[nodiscard]] ::morph::wire::ChangesBody take() {
        unshare();
        ::morph::wire::ChangesBody body;
        body.records.reserve(_records.size());
        for (auto& entry : _records) {
            ::morph::effects::RecordChange change{.record = std::move(entry.record), .keys = std::nullopt};
            if (!entry.whole) {
                change.keys = std::move(entry.keys);
            }
            body.records.push_back(std::move(change));
        }
        body.instances = std::move(_instances);
        _records.clear();
        _recordIndex.clear();
        _instances.clear();
        _seenInstances.clear();
        _keyCount = 0;
        return body;
    }

private:
    /// One record type's merged change.
    struct Entry {
        std::string record;
        bool whole{false};
        std::vector<glz::raw_json> keys;
        std::unordered_set<std::string> seen;
    };

    void addRecord(::morph::effects::RecordChange const& change, bool withKeys = true) {
        auto [found, inserted] = _recordIndex.try_emplace(change.record, _records.size());
        if (inserted) {
            _records.push_back(Entry{.record = change.record, .whole = false, .keys = {}, .seen = {}});
        }
        Entry& entry = _records.at(found->second);
        if (entry.whole) {
            return;
        }
        if (!withKeys || !change.keys) {
            makeWhole(entry);
            return;
        }
        for (auto const& key : *change.keys) {
            if (entry.seen.insert(key.str).second) {
                entry.keys.push_back(key);
                ++_keyCount;
            }
        }
        if (entry.keys.size() > ::morph::effects::kMaxChangeKeys) {
            makeWhole(entry);
        }
    }

    // Merges a held share into the queue's own entries, before anything else
    // is merged with it. Merging a merged body again changes nothing: its keys
    // are distinct and within the bound, and a whole-type record stays whole.
    // A share is held only while the entries are empty, so a throw partway
    // through empties them again and keeps the share: the queue still owes
    // all of it, rather than the part not yet merged being lost.
    void unshare() {
        if (!_shared) {
            return;
        }
        _keyCount = 0;
        try {
            for (auto const& change : _shared->body.records) {
                addRecord(change);
            }
            for (auto const& topic : _shared->body.instances) {
                addInstance(topic.modelType, topic.primary, topic.instance);
            }
        } catch (...) {
            _records.clear();
            _recordIndex.clear();
            _instances.clear();
            _seenInstances.clear();
            _keyCount = _shared->keyCount;
            throw;
        }
        _shared.reset();
    }

    void makeWhole(Entry& entry) {
        _keyCount -= entry.keys.size();
        ++_keyCount;
        entry.whole = true;
        entry.keys = {};
        entry.seen = {};
    }

    void addInstance(std::string_view modelType, std::string_view primary, std::uint64_t instance) {
        if (_seenInstances.emplace(std::string{modelType}, std::string{primary}, instance).second) {
            _instances.push_back(::morph::wire::InstanceTopic{
                .modelType = std::string{modelType}, .primary = std::string{primary}, .instance = instance});
            ++_keyCount;
        }
    }

    std::vector<Entry> _records;
    std::unordered_map<std::string, std::size_t> _recordIndex;
    std::vector<::morph::wire::InstanceTopic> _instances;
    std::set<std::tuple<std::string, std::string, std::uint64_t>> _seenInstances;
    std::size_t _keyCount{0};
    // A share held as it is, while nothing else is queued.
    std::shared_ptr<SharedChanges> _shared;
};

}  // namespace morph::backend::detail
