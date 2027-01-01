// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <morph/reactive/runtime.hpp>
#include <morph/ui/interpreter.hpp>
#include <morph/ui/refetch_hold.hpp>
#include <string>
#include <utility>

/// @file
/// The runs that hold back the reads of the instance they change.

namespace morph::ui::detail {

/// The holds of a session, one for each instance a run on its way changes. Owned by the session; a run holds it
/// weakly, and one that finds it gone finds the session gone too.
class QueryHolds : public std::enable_shared_from_this<QueryHolds> {
public:
    /// An instance: the model's type and the alias's token, as a cache entry names it.
    using Instance = std::pair<std::string, std::string>;

    explicit QueryHolds(Session& session) : _session{&session} {}

    /// Joins a run to its instance's hold.
    [[nodiscard]] std::shared_ptr<QueryHold> join(Instance instance);

    /// Ends a run's part; the last one's end reads what is owed.
    void end(Instance const& instance, std::uint64_t run);

    /// Whether a run holds the instance's reads.
    [[nodiscard]] bool active(std::string const& typeId, std::string const& token) const;

    /// Ends every hold and reads nothing: the caller reads, or there is nothing left to read.
    void drop() { _holds.clear(); }

private:
    Session* _session;
    std::map<Instance, RefetchHold> _holds;
    std::uint64_t _runs = 0;
};

/// One run's part in its instance's hold: from when the run is accepted, so that one still waiting for its turn
/// counts, until it is answered or given up.
class QueryHold {
public:
    QueryHold(std::weak_ptr<QueryHolds> holds, std::shared_ptr<reactive::detail::RuntimeCore> runtime,
              QueryHolds::Instance instance, std::uint64_t run)
        : _holds{std::move(holds)}, _runtime{std::move(runtime)}, _instance{std::move(instance)}, _run{run} {}
    QueryHold(QueryHold const&) = delete;
    QueryHold& operator=(QueryHold const&) = delete;
    QueryHold(QueryHold&&) = delete;
    QueryHold& operator=(QueryHold&&) = delete;
    ~QueryHold();

    /// Ends it, once; a second end does nothing.
    void end();

private:
    std::weak_ptr<QueryHolds> _holds;
    std::shared_ptr<reactive::detail::RuntimeCore> _runtime;
    QueryHolds::Instance _instance;
    std::uint64_t _run;
};

/// Ends a run's hold, if it has one.
inline void endHold(std::shared_ptr<QueryHold> const& hold) {
    if (hold != nullptr) {
        hold->end();
    }
}

}  // namespace morph::ui::detail
