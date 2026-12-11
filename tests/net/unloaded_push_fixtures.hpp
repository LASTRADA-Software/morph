// SPDX-License-Identifier: Apache-2.0
//
// The fixtures of the slow-level table cases over the `net` transport: one server on a socket over
// `bench::WideTableModel` with its recipe level cache attached, and a client that is a UI session over the bridge.
// Shared by the cases in tests/net/test_push_unloaded_rows.cpp and the measurements in tests/bench/net.

#pragma once

#include <chrono>
#include <cstddef>
#include <functional>
#include <glaze/glaze.hpp>
#include <memory>
#include <morph/core/backend.hpp>
#include <morph/core/bridge.hpp>
#include <morph/core/completion.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/remote.hpp>
#include <morph/core/wire.hpp>
#include <morph/net/socket_backend.hpp>
#include <morph/net/socket_server.hpp>
#include <morph/reactive/runtime.hpp>
#include <morph/session/session.hpp>
#include <morph/table/description.hpp>
#include <morph/table/level_cache.hpp>
#include <morph/ui/service_client.hpp>
#include <morph/ui/value.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "table/wide_table_model.hpp"
#include "test_support.hpp"

namespace unloaded_push {

using namespace std::chrono_literals;
namespace ui = morph::ui;
using morph::table::RowId;

constexpr std::string_view kHello = "t-unloaded-hello";
constexpr auto kCoalesce = 20ms;
constexpr std::string_view kWide = bench::kWideModelType;

// Negotiates events for the connection its hello arrives on.
class Hello final : public morph::backend::IEnvelopeService {
public:
    using IEnvelopeService::handle;

    [[nodiscard]] bool serves(std::string_view kind) const override { return kind == kHello; }

    [[nodiscard]] std::string handle(morph::wire::Envelope const& request,
                                     morph::session::IAuthorizer const& /*authorizer*/) override {
        return morph::wire::encode(morph::wire::makeOk(request.callId));
    }

    [[nodiscard]] std::string handle(morph::wire::Envelope const& request,
                                     morph::session::IAuthorizer const& authorizer,
                                     morph::backend::ConnectionFacts& facts) override {
        facts.events = true;
        return handle(request, authorizer);
    }
};

// Takes the principal a client names as verified.
class NamedAuthorizer final : public morph::session::IAuthorizer {
public:
    [[nodiscard]] bool authorize(morph::session::Context const& /*ctx*/, std::string_view /*modelType*/,
                                 std::string_view /*actionType*/) const override {
        return true;
    }

    [[nodiscard]] std::optional<std::string> authenticate(morph::session::Context const& ctx) const override {
        return ctx.principal;
    }
};

// One server on a socket over `WideTableModel` configured as given, its recipe cache attached.
struct WideServer {
    // @p extra is a level cache of the case's own, attached beside the wide table's.
    explicit WideServer(bench::WideTableOptions small,
                        bench::WideTableOptions wide = {.rows = 2'000,
                                                        .columns = 300,
                                                        .seed = 7,
                                                        .loadDelay = {},
                                                        .recipePreloaded = 1.0,
                                                        .recipeBatch = 64,
                                                        .recipeFails = false},
                        std::shared_ptr<morph::table::CellLevelCache> extra = nullptr) {
        bench::WideTableModel::recipeGate().release();
        bench::WideTableModel::configure(wide, small);
        morph::backend::ServerConfig config;
        config.services.push_back(std::make_shared<Hello>());
        config.coalesceWindow = kCoalesce;
        config.tableWork = tableWork;
        server = std::make_shared<morph::backend::RemoteServer>(pool, std::make_shared<NamedAuthorizer>(),
                                                                std::move(config));
        server->attach(bench::WideTableModel::recipeCache());
        if (extra) {
            server->attach(extra);
        }
        socket = std::make_unique<morph::net::SocketServer>(*server, 0);
        REQUIRE(socket->listen());
        url = "ws://127.0.0.1:" + std::to_string(static_cast<unsigned>(socket->port()));
    }

    ~WideServer() { bench::WideTableModel::recipeGate().release(); }

    WideServer(WideServer const&) = delete;
    WideServer& operator=(WideServer const&) = delete;
    WideServer(WideServer&&) = delete;
    WideServer& operator=(WideServer&&) = delete;

    morph::exec::ThreadPoolExecutor pool{4};
    std::shared_ptr<morph::exec::ThreadPoolExecutor> tableWork = std::make_shared<morph::exec::ThreadPoolExecutor>(2);
    std::shared_ptr<morph::backend::RemoteServer> server;
    std::unique_ptr<morph::net::SocketServer> socket;
    std::string url;
};

// Forwards every call, counting page requests (a body without `keys`) and keyed requests apart.
class CountingChannel final : public ui::ModelChannel {
public:
    explicit CountingChannel(std::shared_ptr<ui::ModelChannel> inner) : _inner{std::move(inner)} {}

    [[nodiscard]] morph::async::Completion<std::string> execute(std::string const& actionId,
                                                                std::string const& bodyJson,
                                                                ui::CallOptions options) override {
        if (!actionId.ends_with(".describe")) {
            if (bodyJson.contains(R"("keys")")) {
                ++keyedRequests;
            } else {
                ++pageRequests;
            }
        }
        return _inner->execute(actionId, bodyJson, std::move(options));
    }

    [[nodiscard]] ui::ChannelFacts facts() const override { return _inner->facts(); }

    // NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes): the request counters the cases read after a run
    int pageRequests = 0;
    int keyedRequests = 0;
    // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes)

private:
    std::shared_ptr<ui::ModelChannel> _inner;
};

// One client as a UI session over the bridge: its watches and events go through the session, its window's fetches
// through `Session::read`.
struct SessionClient {
    explicit SessionClient(std::string const& url, ui::Catalog catalog = {}) {
        auto made = std::make_unique<morph::net::SocketBackend>(url);
        socket = made.get();
        REQUIRE(socket->waitForConnected());
        exchange = ui::exchangeOver(*socket, owner);
        bridge = std::make_unique<morph::bridge::Bridge>(std::move(made), owner);
        dispatcher = std::make_unique<ui::BridgeDispatcher>(*bridge, &owner);
        ui::SessionOptions options;
        options.catalog = std::move(catalog);
        options.watcher = ui::watcherOver(exchange, [] { return morph::session::Context{}; }, &owner);
        session = std::make_unique<ui::Session>(runtime, std::move(options));
        socket->setEventHandler([this](morph::wire::EventBody const& event) { session->deliverEvent(event); }, &owner);
        bool negotiated = false;
        morph::wire::Envelope hello;
        hello.kind = std::string{kHello};
        exchange(std::move(hello), [&negotiated](ui::ExchangeReply const& reply) {
            negotiated = reply.has_value() && reply->kind == "ok";
        });
        REQUIRE(pumpUntil([&] { return negotiated; }));
        channel = std::make_shared<CountingChannel>(
            dispatcher->bind(std::string{kWide}, morph::bridge::BindSharing::Private, std::string{}));
    }

    template <typename Done>
    bool pumpUntil(Done done, std::chrono::milliseconds budget = morph::testing::scaledBudget(10s)) {
        auto const deadline = std::chrono::steady_clock::now() + budget;
        while (!done()) {
            if (std::chrono::steady_clock::now() > deadline) {
                return false;
            }
            if (!owner.runOnce()) {
                std::this_thread::sleep_for(1ms);
            }
        }
        return true;
    }

    void pumpFor(std::chrono::milliseconds span) {
        static_cast<void>(pumpUntil([] { return false; }, span));
    }

    // Reads an action's reply text through `Session::read`.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): `read(action, body)` is a test helper whose arguments read differently at each call; a swap would fail the case's own assertion
    std::string read(std::string const& action, std::string const& body) {
        auto json = ui::parseJson(body);
        REQUIRE(json);
        auto value = ui::valueFromJson(*json);
        REQUIRE(value);
        std::optional<std::string> text;
        bool failed = false;
        auto completion = session->read(channel, action, *value);
        completion.then([&text](std::string const& reply) { text = reply; })
            .onError([&failed](std::exception_ptr const&) { failed = true; });
        REQUIRE(pumpUntil([&] { return text.has_value() || failed; }));
        REQUIRE(text.has_value());
        return *text;
    }

    morph::exec::MainThreadExecutor owner;
    morph::reactive::Runtime runtime{owner};
    morph::net::SocketBackend* socket = nullptr;
    ui::Exchange exchange;
    std::unique_ptr<morph::bridge::Bridge> bridge;
    std::unique_ptr<ui::BridgeDispatcher> dispatcher;
    std::unique_ptr<ui::Session> session;
    std::shared_ptr<CountingChannel> channel;
};

inline bench::WideTableOptions gatedOptions() {
    return bench::WideTableOptions{.rows = 1'000,
                                   .columns = 30,
                                   .seed = 7,
                                   .loadDelay = {},
                                   .recipePreloaded = 0.0,
                                   .recipeBatch = 20,
                                   .recipeFails = false};
}

// A window's page fetch as the body of `Table.small`, sorted by key.
inline std::string pageBody(morph::table::PageFetch const& fetch) {
    morph::table::TableQuery query;
    query.sort = {morph::table::SortKey{.column = "id", .dir = morph::table::SortDirection::Ascending}};
    query.columns = fetch.columns;
    query.page = fetch.request;
    return glz::write_json(query).value_or(std::string{});
}

// A window's keyed fetch as the body of `Table.small`, under the same sort.
inline std::string keyedBody(morph::table::RowsFetch const& fetch) {
    morph::table::TableQuery query;
    query.sort = {morph::table::SortKey{.column = "id", .dir = morph::table::SortDirection::Ascending}};
    query.columns = fetch.columns;
    query.page = morph::table::PageRequest{.offset = 0, .limit = 200};
    query.keys = fetch.keys;
    return glz::write_json(query).value_or(std::string{});
}

// Calls @p done every 2 ms until it holds or @p budget runs out; whether it held.
inline bool waitFor(std::function<bool()> const& done,
                    std::chrono::milliseconds budget = morph::testing::scaledBudget(10s)) {
    auto const deadline = std::chrono::steady_clock::now() + budget;
    while (!done()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        std::this_thread::sleep_for(2ms);
    }
    return true;
}

}  // namespace unloaded_push
