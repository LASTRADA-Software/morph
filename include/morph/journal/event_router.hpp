// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <algorithm>
#include <concepts>
#include <functional>
#include <glaze/glaze.hpp>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "action_log.hpp"

/// @file
/// `EventRouter`: the `IActionLog` an `OutboxRelay` delivers domain events through to the actions that consume them.

namespace morph::journal {

/// @brief Thrown by `EventRouter::append` for an entry whose `actionType` no route names.
struct UnroutedEventError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

/// @brief Thrown by `EventRouter::append` for an entry whose `payload` does not decode into its route's event type.
struct EventDecodeError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

/// @brief An `IActionLog` that hands each relayed event to the consumer its event type is routed to, instead of
///        storing it.
///
/// One outbox holds every event type its module writes, and `OutboxRelay` delivers a drained batch to one sink and
/// marks it whole. The router is that sink: each route names one event type (a `LogEntry::actionType`), the type its
/// payload decodes into, and the delivery that turns the event into the consumer's action and dispatches it.
///
/// - An entry whose type no route names is refused with `UnroutedEventError`, never skipped: the relay marks what it
///   delivered, so a skipped event would be marked relayed and lost to the consumer that should have had it.
/// - An entry whose payload does not decode is refused with `EventDecodeError`. Members of the payload the event type
///   does not declare are ignored, so a producer may add a member before its consumers read it.
/// - The delivery is called with the decoded event and the entry, whose `idempotencyKey` is the consumer's dedup key.
///   It must return only once the consumer has answered, and it refuses by throwing: the exception propagates out of
///   `append`, and with it out of `OutboxRelay::relay()`, which leaves the whole batch unmarked for the next pass.
/// - `flush()` does nothing: every `append` that returned has been answered by its consumer.
/// - The router keeps no entry. What an event changed is its consumer's to record, so `entries()` is always empty and
///   a long-running relay grows nothing here.
///
/// Routes are added before the router is handed to a relay and never changed afterwards; `append` only reads them, so
/// one router may be used by several relays at once as long as every delivery may be.
class EventRouter final : public IActionLog {
public:
    /// @brief Routes @p eventType to @p deliver, decoding the payload into @p Event first.
    /// @tparam Event   The event's type: a glaze-readable aggregate, default-constructible.
    /// @tparam Deliver Callable as `void(Event const&, LogEntry const&)`.
    /// @param eventType The `LogEntry::actionType` the producer writes; unique within this router.
    /// @param deliver   Turns the event into the consumer's action and dispatches it, returning once it is answered;
    ///                  throws to refuse the event.
    /// @return This router, to add the next route.
    /// @throws std::invalid_argument if @p eventType is empty or already routed, or @p deliver is empty.
    template <typename Event, typename Deliver>
        requires std::is_default_constructible_v<Event> && std::invocable<Deliver&, Event const&, LogEntry const&>
    // NOLINTNEXTLINE(performance-unnecessary-value-param): taken by value and moved into the route.
    EventRouter& route(std::string eventType, Deliver deliver) {
        std::function<void(Event const&, LogEntry const&)> typed{std::move(deliver)};
        if (!typed) {
            throw std::invalid_argument{"journal::EventRouter: the route for `" + eventType + "` delivers nowhere"};
        }
        if (eventType.empty()) {
            throw std::invalid_argument{"journal::EventRouter: a route names an event type"};
        }
        if (routes(eventType)) {
            throw std::invalid_argument{"journal::EventRouter: `" + eventType + "` is routed twice"};
        }
        _routes.push_back(Route{
            .eventType = std::move(eventType),
            .deliver =
                [typed = std::move(typed)](LogEntry const& entry) {
                    Event event{};
                    if (auto const error = glz::read<glz::opts{.error_on_unknown_keys = false}>(
                            event, std::string_view{entry.payload})) {
                        throw EventDecodeError{"journal::EventRouter: event `" + entry.idempotencyKey + "` of type `" +
                                               entry.actionType +
                                               "` does not decode: " + glz::format_error(error, entry.payload)};
                    }
                    typed(event, entry);
                },
        });
        return *this;
    }

    /// @brief Whether a route names @p eventType.
    /// @param eventType A `LogEntry::actionType`.
    /// @return `true` when an event of that type would be delivered.
    [[nodiscard]] bool routes(std::string_view eventType) const {
        return std::ranges::any_of(_routes, [eventType](Route const& known) { return known.eventType == eventType; });
    }

    /// @brief Delivers @p entry to the route of its `actionType`.
    /// @param entry A relayed outbox row.
    /// @throws UnroutedEventError if no route names its type.
    /// @throws EventDecodeError if its payload does not decode into the route's event type.
    /// @throws std::exception the consumer's refusal, as the delivery threw it.
    void append(LogEntry entry) override {
        for (Route const& known : _routes) {
            if (known.eventType == entry.actionType) {
                known.deliver(entry);
                return;
            }
        }
        throw UnroutedEventError{"journal::EventRouter: no consumer is routed for event type `" + entry.actionType +
                                 "` (event `" + entry.idempotencyKey + "`)"};
    }

    /// @brief Does nothing: every delivery was answered before its `append` returned.
    void flush() override {}

    /// @brief The router keeps no entry.
    /// @param entityKey Ignored.
    /// @return Always empty.
    [[nodiscard]] std::vector<LogEntry> entries(std::string_view entityKey = {}) const override {
        static_cast<void>(entityKey);
        return {};
    }

private:
    struct Route {
        std::string eventType;
        std::function<void(LogEntry const&)> deliver;
    };

    std::vector<Route> _routes;
};

}  // namespace morph::journal
