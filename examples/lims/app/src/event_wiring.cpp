// SPDX-License-Identifier: Apache-2.0
#include "lims/app/event_wiring.hpp"

#include <memory>
#include <morph/journal/action_log.hpp>
#include <morph/journal/event_router.hpp>
#include <morph/journal/outbox.hpp>
#include <span>
#include <string>

#include "lims/billing/models/invoice_model.hpp"
#include "lims/inventory/models/stock_model.hpp"
#include "lims/lab/events/lab_events.hpp"

namespace lims::app {

std::shared_ptr<::morph::journal::EventRouter> labEventRouter(InternalClient& events) {
    auto router = std::make_shared<::morph::journal::EventRouter>();
    router
        ->route<AnalysisPublished>(
            std::string{kAnalysisPublished},
            [&events](AnalysisPublished const& published, ::morph::journal::LogEntry const& entry) {
                static_cast<void>(events.call<InvoiceModel>(RecordBillableLine{
                    .eventId = entry.idempotencyKey,
                    .result = published.result,
                    .sample = published.sample,
                    .analysis = published.analysis,
                    .client = published.client,
                    .site = published.site,
                    .publishedAt = published.publishedAt,
                }));
            })
        .route<ResultCaptured>(std::string{kResultCaptured},
                               [&events](ResultCaptured const& captured, ::morph::journal::LogEntry const& entry) {
                                   static_cast<void>(events.call<StockModel>(RecordConsumption{
                                       .eventId = entry.idempotencyKey,
                                       .result = captured.result,
                                       .sample = captured.sample,
                                       .analysis = captured.analysis,
                                       .site = captured.site,
                                       .capturedAt = captured.capturedAt,
                                   }));
                               });
    return router;
}

std::size_t relayLabEvents(InternalClient& client) {
    ::morph::journal::OutboxRelay relay;
    relay.drainOutbox = [] { return drainLabOutbox(); };
    relay.markRelayed = [](std::span<::morph::journal::LogEntry const> rows) { markLabOutboxRelayed(rows); };
    relay.sink = labEventRouter(client);
    return relay.relay().relayed;
}

}  // namespace lims::app
