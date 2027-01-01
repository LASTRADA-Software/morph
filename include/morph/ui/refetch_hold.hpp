// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <morph/core/callback_scope.hpp>
#include <morph/reactive/scheduler.hpp>
#include <set>
#include <utility>

/// @file
/// @brief The wait of a reader for the runs that will change what it reads.

namespace morph::ui {

/// @brief Holds reads back while runs that change what is read are on their way, for a bounded time.
///
/// The hold begins with the first run and ends with the last one's release, or when the bound has passed since that
/// first run, whichever comes first. Runs that join do not prolong it, so a stream of runs without a pause still reads
/// once per bound. After the bound no run holds any more, those still on their way included; the next run to join
/// begins a hold of its own. What is owed a read meanwhile is the owner's to remember. Used on one thread, the
/// scheduler's.
class RefetchHold {
public:
    /// @brief Joins a run to the hold, beginning one when none is.
    /// @param scheduler Times the bound.
    /// @param bound     The longest the hold lasts, from its first run.
    /// @param run       The run's id.
    /// @param ranOut    Called when the bound passes before the last release; the hold has ended by then. Only the one
    ///                  given with the run that begins the hold is kept. It must not destroy the hold.
    void hold(reactive::Scheduler& scheduler, std::chrono::milliseconds bound, std::uint64_t run,
              std::function<void()> ranOut) {
        if (_runs.empty()) {
            _timer = scheduler.after(bound, _scope.guard([this, ranOut = std::move(ranOut)] {
                _runs.clear();
                ranOut();
            }));
        }
        _runs.insert(run);
    }

    /// @brief Ends a run's part in the hold.
    /// @param run The run's id; one that holds nothing is ignored.
    /// @return `true` when it was the last one: the hold has ended, and what is owed a read is the caller's to read.
    [[nodiscard]] bool release(std::uint64_t run) {
        if (_runs.erase(run) == 0 || !_runs.empty()) {
            return false;
        }
        drop();
        return true;
    }

    /// @brief Ends the hold without a word, whoever holds.
    void drop() {
        _runs.clear();
        _timer = {};
        // A timer that fired and waits for its turn must not end the next hold.
        _scope.reset();
    }

    /// @brief Whether a run holds.
    /// @return It.
    [[nodiscard]] bool active() const noexcept { return !_runs.empty(); }

private:
    std::set<std::uint64_t> _runs;
    reactive::TimerHandle _timer;
    async::CallbackScope _scope;
};

}  // namespace morph::ui
