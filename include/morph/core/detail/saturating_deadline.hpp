// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <chrono>
#include <ratio>

namespace morph::async::detail {

/// @brief `now + delay`, clamped to the time point's range instead of overflowing.
///
/// A clock's duration is usually nanoseconds in a signed 64-bit count, so a delay of a few hundred years, or
/// `milliseconds::max()` -- the natural way to say "never" -- does not fit once converted to it. The plain sum is
/// signed overflow, and in practice wraps into the past, so a deadline meant never to arrive fires at once. A delay
/// past the range gives `TimePoint::max()` (or `min()` for a negative one), which no clock reaches.
///
/// @tparam TimePoint The clock's time point type.
/// @tparam Rep       The delay's count type.
/// @tparam Period    The delay's tick period.
/// @param now   The time the delay is measured from.
/// @param delay How long after @p now.
/// @return `now + delay`, or the time point's maximum (minimum) when that is past it.
template <typename TimePoint, typename Rep, typename Period>
[[nodiscard]] constexpr TimePoint saturatingDeadline(TimePoint now,
                                                     std::chrono::duration<Rep, Period> delay) noexcept {
    using Delay = std::chrono::duration<Rep, Period>;
    using Duration = TimePoint::duration;
    // Compared in the coarser of the two units, where both values fit: a finer delay only shrinks when converted to
    // the clock's unit, and the room in the clock's unit only shrinks when converted to a coarser delay's. Rounding
    // toward zero keeps a delay that passes the check convertible, and the sum at or inside the range.
    auto const exceeds = [delay](Duration room) {
        if constexpr (std::ratio_less_equal_v<Period, typename Duration::period>) {
            auto const converted = std::chrono::duration_cast<Duration>(delay);
            return delay >= Delay::zero() ? converted >= room : converted <= room;
        } else {
            auto const converted = std::chrono::duration_cast<Delay>(room);
            return delay >= Delay::zero() ? delay >= converted : delay <= converted;
        }
    };
    auto const since = now.time_since_epoch();
    if (delay >= Delay::zero()) {
        if (exceeds(since <= Duration::zero() ? Duration::max() : Duration::max() - since)) {
            return TimePoint::max();
        }
    } else if (exceeds(since >= Duration::zero() ? Duration::min() : Duration::min() - since)) {
        return TimePoint::min();
    }
    return now + std::chrono::duration_cast<Duration>(delay);
}

}  // namespace morph::async::detail
