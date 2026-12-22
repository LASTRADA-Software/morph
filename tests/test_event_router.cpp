// SPDX-License-Identifier: Apache-2.0
//
// journal::EventRouter: an outbox relay's sink that delivers each event to the consumer its type is routed to.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <morph/journal/action_log.hpp>
#include <morph/journal/event_router.hpp>
#include <morph/journal/outbox.hpp>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using morph::journal::EventDecodeError;
using morph::journal::EventRouter;
using morph::journal::LogEntry;
using morph::journal::OutboxRelay;
using morph::journal::UnroutedEventError;

// Glaze reflects member names through an external-linkage object, so the event types cannot sit in an anonymous
// namespace.
namespace event_router_test {

struct Published {
    std::int64_t sample = 0;
    std::string analysis;
};

struct Captured {
    std::int64_t result = 0;
};

}  // namespace event_router_test

using event_router_test::Captured;
using event_router_test::Published;

namespace {

LogEntry event(std::string type, std::string key, std::string payload) {
    LogEntry entry;
    entry.actionType = std::move(type);
    entry.idempotencyKey = std::move(key);
    entry.payload = std::move(payload);
    return entry;
}

// An outbox over a vector: drained whole, marked by count.
struct Outbox {
    std::vector<LogEntry> rows;
    std::size_t markCalls = 0;

    OutboxRelay relay(std::shared_ptr<EventRouter> router) {
        OutboxRelay relay;
        relay.drainOutbox = [this] { return rows; };
        relay.markRelayed = [this](std::span<LogEntry const> marked) {
            ++markCalls;
            rows.erase(rows.begin(), rows.begin() + static_cast<std::ptrdiff_t>(marked.size()));
        };
        relay.sink = std::move(router);
        return relay;
    }
};

}  // namespace

// Spec rule: a route decodes the payload into its event type and hands the delivery the event and the entry, whose
// idempotencyKey is the consumer's dedup key; a payload member the type does not declare is ignored.
// Mutation: hand the delivery a default event (sample 0 is seen).
TEST_CASE("event router: an event reaches its route decoded, with its idempotency key", "[journal][outbox][router]") {
    std::vector<std::pair<Published, std::string>> published;
    std::vector<std::int64_t> captured;
    auto const router = std::make_shared<EventRouter>();
    router
        ->route<Published>("lab.Published",
                           [&published](Published const& event, LogEntry const& entry) {
                               published.emplace_back(event, entry.idempotencyKey);
                           })
        .route<Captured>("lab.Captured",
                         [&captured](Captured const& event, LogEntry const&) { captured.push_back(event.result); });
    Outbox outbox;
    outbox.rows = {event("lab.Published", "p:1", R"({"sample":7,"analysis":"pH","addedLater":true})"),
                   event("lab.Captured", "c:1", R"({"result":42})")};
    CHECK(outbox.relay(router).relay().relayed == 2);
    REQUIRE(published.size() == 1);
    CHECK(published.front().first.sample == 7);
    CHECK(published.front().first.analysis == "pH");
    CHECK(published.front().second == "p:1");
    CHECK(captured == std::vector<std::int64_t>{42});
    CHECK(outbox.rows.empty());
    CHECK(outbox.markCalls == 1);
}

// Spec rule: an unrouted type is refused, never skipped, and the batch stays unmarked.
// Mutation: make append return for an unrouted type (the relay marks the batch and the event is lost).
TEST_CASE("event router: an event type no route names is refused and leaves the batch unmarked",
          "[journal][outbox][router]") {
    std::size_t delivered = 0;
    auto const router = std::make_shared<EventRouter>();
    router->route<Captured>("lab.Captured", [&delivered](Captured const&, LogEntry const&) { ++delivered; });
    Outbox outbox;
    outbox.rows = {event("lab.Captured", "c:1", R"({"result":1})"), event("lab.Other", "o:1", "{}")};
    CHECK_THROWS_AS(outbox.relay(router).relay(), UnroutedEventError);
    CHECK_THROWS_WITH(router->append(event("lab.Other", "o:1", "{}")),
                      Catch::Matchers::ContainsSubstring("no consumer is routed for event type `lab.Other`"));
    CHECK(outbox.markCalls == 0);
    CHECK(outbox.rows.size() == 2);
    // The event before the refused one was delivered: delivery is at least once, the consumer dedups by key.
    CHECK(delivered == 1);
    CHECK_FALSE(router->routes("lab.Other"));
    CHECK(router->routes("lab.Captured"));
}

// Spec rule: the consumer's refusal propagates out of relay() and leaves the batch unmarked; the next pass delivers
// the batch again, from its first event.
// Mutation: catch the delivery's exception in append (the batch is marked with the refused event in it).
TEST_CASE("event router: a consumer's refusal propagates out of the relay and the next pass retries",
          "[journal][outbox][router]") {
    std::vector<std::string> keys;
    bool refuse = true;
    auto const router = std::make_shared<EventRouter>();
    router->route<Captured>("lab.Captured", [&](Captured const& event, LogEntry const& entry) {
        if (refuse && event.result == 2) {
            throw std::runtime_error{"action failed validation"};
        }
        keys.push_back(entry.idempotencyKey);
    });
    Outbox outbox;
    outbox.rows = {event("lab.Captured", "c:1", R"({"result":1})"), event("lab.Captured", "c:2", R"({"result":2})"),
                   event("lab.Captured", "c:3", R"({"result":3})")};
    CHECK_THROWS_WITH(outbox.relay(router).relay(), "action failed validation");
    CHECK(outbox.markCalls == 0);
    CHECK(outbox.rows.size() == 3);
    CHECK(keys == std::vector<std::string>{"c:1"});
    refuse = false;
    CHECK(outbox.relay(router).relay().relayed == 3);
    CHECK(keys == std::vector<std::string>{"c:1", "c:1", "c:2", "c:3"});
    CHECK(outbox.rows.empty());
}

// Host code throws: a delivery that throws something that is no std::exception propagates as it is.
TEST_CASE("event router: a delivery's non-standard exception propagates", "[journal][outbox][router]") {
    EventRouter router;
    router.route<Captured>("lab.Captured", [](Captured const&, LogEntry const&) { throw 7; });
    CHECK_THROWS_AS(router.append(event("lab.Captured", "c:1", R"({"result":1})")), int);
}

// Spec rule: a payload that does not decode is refused, never delivered as a default event.
// Mutation: ignore the read's error (the delivery sees a default event).
TEST_CASE("event router: a payload that does not decode is refused", "[journal][outbox][router]") {
    std::size_t delivered = 0;
    auto const router = std::make_shared<EventRouter>();
    router->route<Captured>("lab.Captured", [&delivered](Captured const&, LogEntry const&) { ++delivered; });
    Outbox outbox;
    outbox.rows = {event("lab.Captured", "c:1", R"({"result":"not a number"})")};
    CHECK_THROWS_AS(outbox.relay(router).relay(), EventDecodeError);
    CHECK_THROWS_WITH(router->append(event("lab.Captured", "c:9", "{")), Catch::Matchers::ContainsSubstring("c:9"));
    CHECK(delivered == 0);
    CHECK(outbox.markCalls == 0);
}

// Key scope: an event type is unique within one router; two routers route the same type each to their own consumer.
// Limits and closed sets: an empty type and an empty delivery are refused when the route is added.
TEST_CASE("event router: a route is refused for an empty type, a repeated type or an empty delivery",
          "[journal][outbox][router]") {
    EventRouter router;
    router.route<Captured>("lab.Captured", [](Captured const&, LogEntry const&) {});
    CHECK_THROWS_AS(router.route<Captured>("lab.Captured", [](Captured const&, LogEntry const&) {}),
                    std::invalid_argument);
    CHECK_THROWS_AS(router.route<Captured>("", [](Captured const&, LogEntry const&) {}), std::invalid_argument);
    CHECK_THROWS_AS(router.route<Captured>("lab.Empty", std::function<void(Captured const&, LogEntry const&)>{}),
                    std::invalid_argument);
    CHECK_FALSE(router.routes("lab.Empty"));
    CHECK_FALSE(router.routes(""));

    std::size_t first = 0;
    std::size_t second = 0;
    EventRouter one;
    EventRouter two;
    one.route<Captured>("lab.Captured", [&first](Captured const&, LogEntry const&) { ++first; });
    two.route<Captured>("lab.Captured", [&second](Captured const&, LogEntry const&) { ++second; });
    two.append(event("lab.Captured", "c:1", R"({"result":1})"));
    CHECK(first == 0);
    CHECK(second == 1);
}

// Spec rule: the router keeps no entry, and flush does nothing.
// Mutation: keep each delivered entry (entries() then reports it).
TEST_CASE("event router: the router keeps no entry", "[journal][outbox][router]") {
    EventRouter router;
    router.route<Captured>("lab.Captured", [](Captured const&, LogEntry const&) {});
    router.append(event("lab.Captured", "c:1", R"({"result":1})"));
    router.flush();
    CHECK(router.entries().empty());
    CHECK(router.entries("c:1").empty());
    CHECK(router.owner() == nullptr);
}
