// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <memory>
#include <morph/journal/event_router.hpp>

#include "lims/app/internal_client.hpp"

/// @file
/// The one place lab's events meet their consumers: a router that hands each of lab's events to its consumer's
/// action through an internal client (`lab.AnalysisPublished` to billing, `lab.ResultCaptured` to inventory), and one
/// relay pass over lab's outbox into it.

namespace lims::app {

/// @brief The router the server relays lab's outbox into: analysis-published to billing's `RecordBillableLine`,
///        result-captured to inventory's `RecordConsumption`, both dispatched through @p events and answered before
///        the next event is delivered. Any other event type is refused.
/// @param events The events principal's client. Borrowed: it must outlive the router.
/// @return The router.
[[nodiscard]] std::shared_ptr<::morph::journal::EventRouter> labEventRouter(InternalClient& events);

/// @brief One relay pass: every event in lab's outbox to the consumer of its type, then marked relayed.
/// @param client The events principal's client.
/// @return How many events were relayed.
/// @throws std::exception from a consumer; the batch is then left unmarked and the next pass retries it.
std::size_t relayLabEvents(InternalClient& client);

}  // namespace lims::app
