// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <morph/table/data_source.hpp>
#include <string>
#include <tuple>
#include <utility>

/// @file
/// The order of the row edits a session has out, across the tables that made them.

namespace morph::ui::detail {

/// The edits of one row of one instance, one at a time and in the order they were made, whichever table made them. A
/// table that closes or goes to another record leaves its waiting edits here, and a table opened on the same record
/// meanwhile has its own sent after them. Owned by the session: a callback holds it weakly, and one that finds it gone
/// finds the session gone too.
class EditLanes : public std::enable_shared_from_this<EditLanes> {
public:
    /// Told once the edit has settled, with the row's key by then: what waits is sent under that key.
    using Settled = std::function<void(table::RowId const& now)>;
    /// Sends an edit of the row whose key is given.
    using Send = std::function<void(table::RowId const& row, Settled settled)>;

    /// Whose edits: the table's record, the instance's token and the row's key.
    using Lane = std::tuple<std::string, std::string, table::RowId>;

    /// Sends an edit: now, or after the earlier ones of its lane have settled.
    void add(Lane const& lane, Send send) {
        auto const [found, idle] = _lanes.try_emplace(lane);
        found->second.push_back(std::move(send));
        if (idle) {
            next(lane);
        }
    }

    /// Whether nothing is out.
    [[nodiscard]] bool empty() const noexcept { return _lanes.empty(); }

private:
    // Sends the lane's first; it stays at the front, as the mark that the lane is busy, until it settles.
    void next(Lane const& lane) {
        auto const found = _lanes.find(lane);
        if (found == _lanes.end()) {
            return;
        }
        if (found->second.empty()) {
            _lanes.erase(found);
            return;
        }
        Send const send = std::exchange(found->second.front(), {});
        send(std::get<table::RowId>(lane), [weak = weak_from_this(), lane](table::RowId const& now) {
            if (std::shared_ptr<EditLanes> const self = weak.lock()) {
                self->settled(lane, now);
            }
        });
    }

    void settled(Lane const& lane, table::RowId const& now) {
        auto const found = _lanes.find(lane);
        if (found == _lanes.end() || found->second.empty()) {
            return;
        }
        found->second.pop_front();
        if (std::get<table::RowId>(lane) == now) {
            next(lane);
            return;
        }
        // The row has a new key, whose own lane may be busy: what waited goes behind it.
        std::deque<Send> waiting = std::move(found->second);
        _lanes.erase(found);
        Lane const target{std::get<0>(lane), std::get<1>(lane), now};
        for (Send& send : waiting) {
            add(target, std::move(send));
        }
    }

    std::map<Lane, std::deque<Send>> _lanes;
};

}  // namespace morph::ui::detail
