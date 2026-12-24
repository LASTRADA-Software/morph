// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>

namespace morph::ui::chat {

/// @brief Whether @p elapsed has reached @p limit, compared without converting the limit to the clock's unit when it
///        does not fit there: a limit past the clock's range, such as the largest count of minutes, is never reached.
/// @tparam Rep    The limit's representation.
/// @tparam Period The limit's unit.
/// @param elapsed The time since the start, in the steady clock's unit.
/// @param limit   The limit.
/// @return Whether @p elapsed is at least @p limit.
template <class Rep, class Period>
[[nodiscard]] constexpr bool reachedLimit(std::chrono::steady_clock::duration elapsed,
                                          std::chrono::duration<Rep, Period> limit) noexcept {
    using Tick = std::chrono::steady_clock::duration;
    using Limit = std::chrono::duration<Rep, Period>;
    if (limit >= std::chrono::duration_cast<Limit>(Tick::max())) {
        return false;
    }
    return elapsed >= std::chrono::duration_cast<Tick>(limit);
}

/// @brief Whether @p elapsed is past @p limit, under the same rule as `reachedLimit`.
/// @tparam Rep    The limit's representation.
/// @tparam Period The limit's unit.
/// @param elapsed The time since the start, in the steady clock's unit.
/// @param limit   The limit.
/// @return Whether @p elapsed is more than @p limit.
template <class Rep, class Period>
[[nodiscard]] constexpr bool pastLimit(std::chrono::steady_clock::duration elapsed,
                                       std::chrono::duration<Rep, Period> limit) noexcept {
    using Tick = std::chrono::steady_clock::duration;
    using Limit = std::chrono::duration<Rep, Period>;
    if (limit >= std::chrono::duration_cast<Limit>(Tick::max())) {
        return false;
    }
    return elapsed > std::chrono::duration_cast<Tick>(limit);
}

}  // namespace morph::ui::chat
