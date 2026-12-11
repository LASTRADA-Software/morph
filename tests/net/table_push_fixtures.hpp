// SPDX-License-Identifier: Apache-2.0
//
// The server and client fixtures of the table cases over the `net` transport: one server on a socket with the tables
// authorizer, and clients sending raw envelopes as a named principal. Shared by the cases in
// tests/net/test_push_tables.cpp and the measurements in tests/bench/net.

#pragma once

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <glaze/glaze.hpp>
#include <memory>
#include <morph/core/backend.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/remote.hpp>
#include <morph/core/wire.hpp>
#include <morph/net/socket_backend.hpp>
#include <morph/net/socket_server.hpp>
#include <morph/session/session.hpp>
#include <morph/table/description.hpp>
#include <morph/ui/service_client.hpp>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "table/wide_table_model.hpp"
#include "test_support.hpp"

namespace table_push {

using namespace std::chrono_literals;
namespace ui = morph::ui;

constexpr std::string_view kHello = "t-tables-hello";
constexpr auto kCoalesce = 20ms;

// Negotiates events for the connection its hello arrives on, as the UI service's `ui-hello` does.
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

// Takes the principal a client names as verified, refuses `bob` every action holding `PtModel.second`, and refuses
// `viewer` the edit action of `editnet::Specimens`.
class TablesAuthorizer final : public morph::session::IAuthorizer {
public:
    [[nodiscard]] bool authorize(morph::session::Context const& ctx, std::string_view /*modelType*/,
                                 std::string_view actionType) const override {
        if (ctx.principal == "viewer") {
            return actionType != "Lims_EditSpecimenCount";
        }
        if (ctx.principal != "bob") {
            return true;
        }
        return actionType != "Table.second" && actionType != "EditSecond" && actionType != "EditBoth";
    }

    [[nodiscard]] std::optional<std::string> authenticate(morph::session::Context const& ctx) const override {
        return ctx.principal;
    }
};

// A pool that records the threads its tasks run on.
class RecordingPool final : public morph::exec::IExecutor {
public:
    explicit RecordingPool(std::size_t threads = 2) : _pool{threads} {}

    void post(std::function<void()> task) override {
        _pool.post([this, task = std::move(task)] {
            {
                std::scoped_lock const lock{_mutex};
                _threads.insert(std::this_thread::get_id());
            }
            task();
        });
    }

    [[nodiscard]] bool isSerial() const noexcept override { return false; }

    std::set<std::thread::id> threads() {
        std::scoped_lock const lock{_mutex};
        return _threads;
    }

private:
    std::mutex _mutex;
    std::set<std::thread::id> _threads;
    morph::exec::ThreadPoolExecutor _pool;
};

// One client as `principal`: raw envelopes over a socket, and the `changes` events it receives.
struct Client {
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): `Client(url, principal)` is a test helper whose arguments read differently at each call; a swap would fail the case's own assertion
    Client(std::string const& url, std::string principal) : _principal{std::move(principal)} {
        socket = std::make_unique<morph::net::SocketBackend>(url);
        REQUIRE(socket->waitForConnected());
        exchange = ui::exchangeOver(*socket, owner);
        socket->setEventHandler(
            [this](morph::wire::EventBody const& event) {
                if (event.topic != morph::wire::kChangesTopic) {
                    return;
                }
                auto body = morph::wire::readChangesBody(event.payload.str);
                REQUIRE(body);
                changes.push_back(std::move(*body));
            },
            &owner);
        morph::wire::Envelope hello;
        hello.kind = std::string{kHello};
        auto const sent = send(std::move(hello));
        REQUIRE(sent.kind == "ok");
    }

    // Sends @p request as this client's principal and waits for its reply.
    morph::wire::Envelope send(morph::wire::Envelope request) {
        request.session.principal = _principal;
        std::optional<ui::ExchangeReply> reply;
        exchange(std::move(request), [&reply](ui::ExchangeReply answer) { reply = std::move(answer); });
        REQUIRE(pumpUntil([&] { return reply.has_value(); }));
        REQUIRE(reply->has_value());
        return **reply;
    }

    // Watches @p records; returns the refused ones.
    std::vector<std::string> watch(std::vector<std::string> records) {
        morph::wire::Envelope env;
        env.kind = std::string{morph::wire::kWatchKind};
        env.body =
            glz::write_json(morph::wire::WatchBody{.records = std::move(records), .instances = {}, .replace = false})
                .value_or(std::string{});
        auto const reply = send(std::move(env));
        REQUIRE(reply.kind == "ok");
        auto const parsed = morph::wire::readWatchReply(reply.body);
        REQUIRE(parsed);
        return parsed->refusedRecords;
    }

    // Registers a private PtModel or WideTableModel instance.
    std::uint64_t create(std::string const& modelType) {
        auto const reply = send(morph::wire::makeRegister(modelType));
        REQUIRE(reply.kind == "ok");
        return reply.modelId;
    }

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): `execute(instance, modelType, action, body)` is a test helper whose arguments read differently at each call; a swap would fail the case's own assertion
    morph::wire::Envelope execute(std::uint64_t instance, std::string const& modelType, std::string const& action,
                                  std::string body) {
        morph::wire::Envelope env;
        env.kind = "execute";
        env.modelId = instance;
        env.modelType = modelType;
        env.actionType = action;
        env.body = std::move(body);
        return send(std::move(env));
    }

    template <typename Done>
    bool pumpUntil(Done done, std::chrono::milliseconds budget = morph::testing::scaledBudget(5s)) {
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

    // Runs the owner's tasks for @p span, so an event that would arrive arrives.
    void pumpFor(std::chrono::milliseconds span) {
        static_cast<void>(pumpUntil([] { return false; }, span));
    }

    // The keys of every change of @p record received so far, and whether one came without keys.
    std::vector<std::string> keysOf(std::string_view record, bool* whole = nullptr) const {
        std::vector<std::string> keys;
        for (auto const& body : changes) {
            for (auto const& change : body.records) {
                if (change.record != record) {
                    continue;
                }
                if (!change.keys) {
                    if (whole != nullptr) {
                        *whole = true;
                    }
                    continue;
                }
                for (auto const& key : *change.keys) {
                    keys.push_back(key.str);
                }
            }
        }
        return keys;
    }

    // NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes): the client's executor, socket, exchange and received changes, which the cases drive and read directly
    morph::exec::MainThreadExecutor owner;
    std::unique_ptr<morph::net::SocketBackend> socket;
    ui::Exchange exchange;
    std::vector<morph::wire::ChangesBody> changes;
    // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes)

private:
    std::string _principal;
};

inline morph::table::GenericPage pageOf(morph::wire::Envelope const& reply) {
    REQUIRE(reply.kind == "ok");
    morph::table::GenericPage page;
    REQUIRE_FALSE(glz::read_json(page, reply.body));
    return page;
}

// A server whose `tableWork` and view cache a case configures, `WideTableModel`'s recipe cache attached.
struct ViewServer {
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): `ViewServer(maxViewBytes)` is a test helper whose arguments read differently at each call; a swap would fail the case's own assertion
    explicit ViewServer(std::size_t maxViewBytes = 64U << 20U, std::size_t tableThreads = 2)
        : tableWork{std::make_shared<RecordingPool>(tableThreads)} {
        morph::backend::ServerConfig config;
        config.services.push_back(std::make_shared<Hello>());
        config.coalesceWindow = kCoalesce;
        config.tableWork = tableWork;
        config.views.maxBytes = maxViewBytes;
        config.views.onCompute = [this] {
            {
                std::scoped_lock const lock{mutex};
                computedOn.insert(std::this_thread::get_id());
            }
            if (gate) {
                gate();
            }
        };
        server = std::make_shared<morph::backend::RemoteServer>(pool, std::make_shared<TablesAuthorizer>(),
                                                                std::move(config));
        server->attach(bench::WideTableModel::recipeCache());
        socket = std::make_unique<morph::net::SocketServer>(*server, 0);
        REQUIRE(socket->listen());
        url = "ws://127.0.0.1:" + std::to_string(static_cast<unsigned>(socket->port()));
    }

    std::set<std::thread::id> computeThreads() {
        std::scoped_lock const lock{mutex};
        return computedOn;
    }

    morph::exec::ThreadPoolExecutor pool{4};
    std::shared_ptr<RecordingPool> tableWork;
    std::mutex mutex;
    std::set<std::thread::id> computedOn;
    // Called where a view's computation starts, when set; set before any request.
    std::function<void()> gate;
    std::shared_ptr<morph::backend::RemoteServer> server;
    std::unique_ptr<morph::net::SocketServer> socket;
    std::string url;
};

}  // namespace table_push
