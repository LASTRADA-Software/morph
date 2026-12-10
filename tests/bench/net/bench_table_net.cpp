// SPDX-License-Identifier: Apache-2.0
//
// Table measurements over the `net` transport: a server on a socket with real clients, so a figure includes the
// framing, the socket and the server's own threads. Every case is tagged [.benchmark]; run it by tag on a Release
// build:
//
//   morph_bench_table_net "[.benchmark]"
//
// Each scenario writes its samples as benchmark records (tests/bench/bench_harness.hpp) when MORPH_BENCH_OUT is set,
// with the counts a run must reproduce exactly: views computed and evicted, bytes held, requests a change costs.
// A POSIX build only: the sockets are the transport's.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <glaze/glaze.hpp>
#include <memory>
#include <morph/core/bridge.hpp>
#include <morph/core/completion.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/wire.hpp>
#include <morph/net/socket_backend.hpp>
#include <morph/reactive/runtime.hpp>
#include <morph/session/session.hpp>
#include <morph/table/description.hpp>
#include <morph/table/level_cache.hpp>
#include <morph/table/query.hpp>
#include <morph/ui/service_client.hpp>
#include <morph/ui/table_rows.hpp>
#include <optional>
#include <print>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "bench/bench_harness.hpp"
#include "net/table_push_fixtures.hpp"
#include "net/unloaded_push_fixtures.hpp"
#include "table/wide_table_model.hpp"

namespace {

using namespace std::chrono_literals;
namespace ui = morph::ui;
using morph::table::RowId;
using table_push::Client;
using table_push::pageOf;
using table_push::ViewServer;
using unloaded_push::gatedOptions;
using unloaded_push::keyedBody;
using unloaded_push::pageBody;
using unloaded_push::SessionClient;
using unloaded_push::waitFor;
using unloaded_push::WideServer;

// The view cache's bound for C1 to C3. A view of the 100,000-row table that has served a page holds about 4.4 MB (its
// row order, its order keys and its row lookup); a bound under that evicts a view the moment it is stored, so no
// request ever finds one and every request that does not overlap a running computation computes again. The bound
// holds one such view with room to spare, and the fifty sorts of C3, about 0.5 MB each before a page is read from
// them, overflow it.
constexpr std::size_t kViewBound = 8UZ << 20U;

}  // namespace

TEST_CASE("table benchmark: C1 C2 C3 many clients over the bridge", "[.benchmark][net]") {
    bench::WideTableModel::recipeGate().release();
    bench::WideTableModel::configure(
        {.rows = 100'000, .columns = 300, .seed = 7, .loadDelay = {}, .recipePreloaded = 1.0},
        {.rows = 1'000, .columns = 30, .seed = 7, .loadDelay = {}, .recipePreloaded = 1.0});
    ViewServer const server{kViewBound};
    std::vector<std::unique_ptr<Client>> clients;
    std::vector<std::uint64_t> instances;
    for (int i = 0; i < 50; ++i) {
        clients.push_back(std::make_unique<Client>(server.url, "alice"));
        instances.push_back(clients.back()->create(std::string{bench::kWideModelType}));
    }
    auto const ask = [&](std::size_t i, std::string const& body) {
        morph::wire::Envelope env;
        env.kind = "execute";
        env.modelId = instances[i];
        env.modelType = std::string{bench::kWideModelType};
        env.actionType = "Table.wide";
        env.body = body;
        env.session.principal = "alice";
        return env;
    };
    std::string const sorted = R"({"sort":[{"column":"d000","dir":"asc"}],"columns":["id","d000"],)"
                               R"("page":{"offset":0,"limit":50}})";
    // C1: fifty concurrent refetches of one sorted view after a new order-level generation, repeated: each round
    // stores a level value, which retires the view, and asks again from every client. The first round is not timed:
    // it serves the table, which loads the preloaded rows of the level, so the value a later round stores exists.
    auto const cache = bench::WideTableModel::recipeCache();
    std::vector<morph::table::Cell> cells(20);
    std::vector<double> c1Samples;
    std::size_t c1Computed = 0;
    for (int round = -1; round < 7; ++round) {
        if (round >= 0) {
            REQUIRE(cache->snapshot()->read(morph::table::RowId{std::int64_t{1}}, cells) ==
                    morph::table::LevelRead::Loaded);
            morph::table::detail::LevelCacheAccess::store(
                *cache, std::vector<std::pair<morph::table::RowId, std::vector<morph::table::Cell>>>{
                            {morph::table::RowId{std::int64_t{1}}, cells}});
        }
        std::vector<std::optional<ui::ExchangeReply>> replies(clients.size());
        auto const computedBefore = server.server->viewStats().computations;
        auto const began = std::chrono::steady_clock::now();
        for (std::size_t i = 0; i < clients.size(); ++i) {
            clients[i]->exchange(ask(i, sorted),
                                 [&replies, i](ui::ExchangeReply answer) { replies[i] = std::move(answer); });
        }
        for (std::size_t i = 0; i < clients.size(); ++i) {
            REQUIRE(clients[i]->pumpUntil([&] { return replies[i].has_value(); }, 60s));
        }
        if (round >= 0) {
            c1Samples.push_back(
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count());
            c1Computed = server.server->viewStats().computations - computedBefore;
        }
    }
    std::println(
        "| C1 | fifty concurrent refetches of one sorted view, 100,000 x 300: {:.1f} ms median, {} computed |",
        morph::bench::summarize(c1Samples).median, c1Computed);
    morph::bench::Case c1{"table-net", "C1 fifty concurrent refetches of one sorted view"};
    c1.param("rows", 100'000).param("columns", 300).param("clients", clients.size());
    c1.time("wall", c1Samples);
    // One computation answers the fifty requests that arrive while it runs, and the entry then answers the rest.
    c1.gateMax(1).count("views computed", static_cast<double>(c1Computed));

    // C2: distinct sorts computed one after another; each sort's own time is a sample.
    auto const computed = server.server->viewStats().computations;
    std::vector<double> c2Samples;
    for (int column = 1; column <= 20; ++column) {
        auto const began = std::chrono::steady_clock::now();
        static_cast<void>(pageOf(clients[0]->execute(
            instances[0], std::string{bench::kWideModelType}, "Table.wide",
            std::format(
                R"({{"sort":[{{"column":"i{:03}","dir":"asc"}}],"columns":["id"],"page":{{"offset":0,"limit":10}}}})",
                column))));
        c2Samples.push_back(
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count());
    }
    auto const c2Computed = server.server->viewStats().computations - computed;
    std::println("| C2 | views computed one after another: {:.1f} ms median each ({} views) |",
                 morph::bench::summarize(c2Samples).median, c2Computed);
    morph::bench::Case c2{"table-net", "C2 distinct sorts computed one after another"};
    c2.param("rows", 100'000).param("columns", 300);
    c2.time("wall per view", c2Samples);
    c2.count("views computed", static_cast<double>(c2Computed));

    // C3: fifty sorts against a bound that holds fewer views than that.
    for (int column = 21; column <= 50; ++column) {
        static_cast<void>(pageOf(clients[0]->execute(
            instances[0], std::string{bench::kWideModelType}, "Table.wide",
            std::format(
                R"({{"sort":[{{"column":"i{:03}","dir":"asc"}}],"columns":["id"],"page":{{"offset":0,"limit":10}}}})",
                column))));
    }
    auto const stats = server.server->viewStats();
    std::println("| C3 | after fifty sorts: {} bytes held of a {} bound, {} evictions |", stats.bytes, kViewBound,
                 stats.evictions);
    morph::bench::Case c3{"table-net", "C3 fifty sorts against a bounded view cache"};
    c3.param("rows", 100'000).param("columns", 300).param("bound bytes", static_cast<double>(kViewBound));
    c3.size("view bytes held", static_cast<double>(stats.bytes));
    c3.count("views evicted", static_cast<double>(stats.evictions));
}

namespace {

// The wide fixture's 100,000 x 300 table, every level loaded: configured before a server attaches its recipe cache,
// as every case of this file does.
struct WideFixture {
    WideFixture() {
        bench::WideTableModel::recipeGate().release();
        bench::WideTableModel::configure(
            {.rows = 100'000, .columns = 300, .seed = 7, .loadDelay = {}, .recipePreloaded = 1.0},
            {.rows = 1'000, .columns = 30, .seed = 7, .loadDelay = {}, .recipePreloaded = 1.0});
    }
};

// A link with @p latency each way in front of a model's channel: a call leaves after the latency and its reply is
// handed on the latency after it lands, both slept on the client's owner, so the server's work in between is
// measured as it is. It counts the first-page fetches it carries: the round trips a change of the query costs.
class SlowLink final : public ui::ModelChannel {
public:
    SlowLink(std::shared_ptr<ui::ModelChannel> inner, morph::exec::IExecutor& owner, std::chrono::milliseconds latency)
        : _inner{std::move(inner)}, _owner{&owner}, _latency{latency} {}

    [[nodiscard]] morph::async::Completion<std::string> execute(std::string const& actionId,
                                                                std::string const& bodyJson,
                                                                ui::CallOptions options) override {
        bool const page = !actionId.ends_with(".describe") && !bodyJson.contains(R"("keys")") &&
                          !bodyJson.contains(R"("distinct")") && bodyJson.contains(R"("offset":0)");
        if (page) {
            ++firstPages;
        }
        std::this_thread::sleep_for(_latency);
        auto [completion, promise] = morph::async::Completion<std::string>::makeSettleable(_owner);
        auto const settle = std::make_shared<morph::async::Completion<std::string>::Promise>(std::move(promise));
        auto const latency = _latency;
        auto sent = _inner->execute(actionId, bodyJson, std::move(options));
        sent.then([this, settle, latency, page](std::string const& reply) {
            std::this_thread::sleep_for(latency);
            if (page) {
                ++answeredPages;
            }
            settle->resolve(reply);
        });
        sent.onError([settle](std::exception_ptr const& error) { settle->reject(error); });
        return std::move(completion);
    }

    [[nodiscard]] ui::ChannelFacts facts() const override { return _inner->facts(); }

    // NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes): the page counters the case reads after the run
    int firstPages = 0;
    int answeredPages = 0;
    // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes)

private:
    std::shared_ptr<ui::ModelChannel> _inner;
    morph::exec::IExecutor* _owner;
    std::chrono::milliseconds _latency;
};

// One client as a UI session over the bridge, its model's calls through a `SlowLink`: what a model-backed table's
// `WindowRows` reads through.
struct SessionOverLink {
    SessionOverLink(std::string const& url, std::chrono::milliseconds latency) {
        auto made = std::make_unique<morph::net::SocketBackend>(url);
        socket = made.get();
        REQUIRE(socket->waitForConnected());
        exchange = ui::exchangeOver(*socket, owner);
        bridge = std::make_unique<morph::bridge::Bridge>(std::move(made), owner);
        dispatcher = std::make_unique<ui::BridgeDispatcher>(*bridge, &owner);
        ui::SessionOptions options;
        options.watcher = ui::watcherOver(exchange, [] { return morph::session::Context{}; }, &owner);
        session = std::make_unique<ui::Session>(runtime, std::move(options));
        socket->setEventHandler([this](morph::wire::EventBody const& event) { session->deliverEvent(event); }, &owner);
        bool negotiated = false;
        morph::wire::Envelope hello;
        hello.kind = std::string{table_push::kHello};
        exchange(std::move(hello), [&negotiated](ui::ExchangeReply const& reply) {
            negotiated = reply.has_value() && reply->kind == "ok";
        });
        REQUIRE(pumpUntil([&] { return negotiated; }));
        link = std::make_shared<SlowLink>(
            dispatcher->bind(std::string{bench::kWideModelType}, morph::bridge::BindSharing::Private, std::string{}),
            owner, latency);
    }

    template <typename Done>
    bool pumpUntil(Done done, std::chrono::milliseconds budget = 10s) {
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

    // The table's description, read as `Table.<table>.describe` through the session.
    morph::table::TableDescription describe(std::string const& table) {
        std::optional<std::string> text;
        bool failed = false;
        auto completion = session->read(link, "Table." + table + ".describe", ui::Value{ui::ValueRecord{}});
        completion.then([&text](std::string const& reply) { text = reply; })
            .onError([&failed](std::exception_ptr const&) { failed = true; });
        REQUIRE(pumpUntil([&] { return text.has_value() || failed; }));
        REQUIRE(text.has_value());
        morph::table::TableDescription description;
        REQUIRE_FALSE(glz::read<glz::opts{.error_on_unknown_keys = false}>(description, *text));
        return description;
    }

    morph::exec::MainThreadExecutor owner;
    morph::reactive::Runtime runtime{owner};
    morph::net::SocketBackend* socket = nullptr;
    ui::Exchange exchange;
    std::unique_ptr<morph::bridge::Bridge> bridge;
    std::unique_ptr<ui::BridgeDispatcher> dispatcher;
    std::unique_ptr<ui::Session> session;
    std::shared_ptr<SlowLink> link;
};

// A table's rows over `wide` through the link, showing rows 0 to 30 of the columns @p columns names, and whether
// the rows took a first page that came after `expect` was called.
struct WideWindow {
    WideWindow(SessionOverLink& client, std::vector<std::string> columns)
        : link{client.link},
          rows{std::make_shared<ui::WindowRows>(
              *client.session,
              ui::WindowRowsOptions{
                  .channel = client.link, .table = "wide", .records = {}, .pageSize = 200, .maxPages = 8})},
          shown{std::move(columns)} {
        rows->onChange([this](morph::table::ViewChange const& /*change*/) {
            if (link->answeredPages > mark && rows->row(0).has_value()) {
                accepted = true;
            }
        });
        rows->setDescription(client.describe("wide"));
        rows->visible(0, 30, shown);
    }

    // From now on, a first page answered after this call is the one awaited.
    void expect() {
        mark = link->answeredPages;
        accepted = false;
    }

    std::shared_ptr<SlowLink> link;
    std::shared_ptr<ui::WindowRows> rows;
    std::vector<std::string> shown;
    int mark = 0;
    bool accepted = false;
};

}  // namespace

// B3, recorded and not a gate. 50 ms each way, through the rows a model-backed table reads: a header sort's new
// chain to the accepted page (bound 150 ms), and the filter the last key of a text condition sends to the accepted
// page (bound 150 ms after the filter menu's 250 ms debounce, which "a condition applies once after typing pauses"
// gates in the unit tests). Each change costs one round trip: one first-page fetch. Unbuilt on the host that wrote it,
// and its mutation not run: WindowRows sending a query change twice (restart called a second time in `setSort` or
// `setFilter`) makes `firstPages` grow by two.
TEST_CASE("table benchmark: a sort change and a text filter over a socket with 50 ms each way",
          "[.benchmark][table]") {
    WideFixture const fixture;
    ViewServer const server{};
    SessionOverLink client{server.url, 50ms};
    WideWindow window{client, {"id", "d000", "t011"}};
    REQUIRE(client.pumpUntil([&] { return window.accepted; }, 60s));

    // Each round changes the sort's direction, so the chain is always new and always fetches its first page.
    std::vector<double> sortSamples;
    int sortFetches = 0;
    for (int round = 0; round < 7; ++round) {
        auto const direction =
            round % 2 == 0 ? morph::table::SortDirection::Ascending : morph::table::SortDirection::Descending;
        int const before = client.link->firstPages;
        window.expect();
        auto const began = std::chrono::steady_clock::now();
        REQUIRE(window.rows->setSort({morph::table::SortKey{.column = "d000", .dir = direction}}).has_value());
        REQUIRE(client.pumpUntil([&] { return window.accepted; }, 10s));
        sortSamples.push_back(
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count());
        sortFetches = client.link->firstPages - before;
        CHECK(sortFetches == 1);
    }

    // Each round is the filter a different last key of a text condition sends.
    std::vector<double> filterSamples;
    int filterFetches = 0;
    for (std::string_view const text : {"a", "e", "i", "o", "u", "n", "r"}) {
        int const before = client.link->firstPages;
        window.expect();
        morph::table::FilterEntry contains;
        contains.contains = std::string{text};
        morph::table::FilterSpec filter;
        filter.columns.insert_or_assign(
            "t011",
            morph::table::ColumnFilter{.combine = morph::table::Combine::Any, .include = {contains}, .exclude = {}});
        auto const began = std::chrono::steady_clock::now();
        REQUIRE(window.rows->setFilter(filter).has_value());
        REQUIRE(client.pumpUntil([&] { return window.accepted; }, 10s));
        filterSamples.push_back(
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count());
        filterFetches = client.link->firstPages - before;
        CHECK(filterFetches == 1);
    }

    std::println(
        "| B3 | sort on d000, 100,000 x 300, 50 ms each way, to the accepted page: {:.1f} ms median (bound 150) |",
        morph::bench::summarize(sortSamples).median);
    std::println(
        "| B3 | a text filter's query to the accepted page, 50 ms each way: {:.1f} ms median (bound 150 after the "
        "250 ms debounce) |",
        morph::bench::summarize(filterSamples).median);
    morph::bench::Case sort{"table-net", "B3 a sort change to the accepted page"};
    sort.param("rows", 100'000).param("columns", 300).param("latency ms", 50);
    sort.time("wall", sortSamples);
    sort.count("first-page fetches", sortFetches);
    morph::bench::Case filtered{"table-net", "B3 a text filter to the accepted page"};
    filtered.param("rows", 100'000).param("columns", 300).param("latency ms", 50);
    filtered.time("wall", filterSamples);
    filtered.count("first-page fetches", filterFetches);
}

// D9: the server side of a values list, a `distinct` query on `t011` to its reply (bound 150 ms from the menu's
// opening to the list shown, which this figure does not include the client's drawing in).
TEST_CASE("table benchmark: a server-mode values list from open to shown", "[.benchmark][table]") {
    WideFixture const fixture;
    ViewServer const server{};
    Client client{server.url, "alice"};
    auto const instance = client.create(std::string{bench::kWideModelType});
    std::size_t values = 0;
    std::size_t distinct = 0;
    auto const samples = morph::bench::repeat({.warmup = 1, .runs = 9}, [&] {
        auto const listed = pageOf(
            client.execute(instance, std::string{bench::kWideModelType}, "Table.wide",
                           R"({"distinct":{"column":"t011","search":"","bucket":"value","offset":0,"limit":200}})"));
        REQUIRE(listed.distinct.has_value());
        values = listed.distinct->values.size();
        distinct = static_cast<std::size_t>(listed.distinct->distinct);
    });
    CHECK(values > 0);
    std::println(
        "| D9 | values list of t011, 100,000 rows, the server's reply: {:.1f} ms median, {} values of {} (bound 150) "
        "|",
        morph::bench::summarize(samples).median, values, distinct);
    morph::bench::Case bench{"table-net", "D9 a values list from open to shown"};
    bench.param("rows", 100'000).param("column", "t011");
    bench.time("wall", samples);
    bench.count("values listed", static_cast<double>(values));
    bench.count("distinct values", static_cast<double>(distinct));
}

// E1 and E2 over the bridge: the first page of the sorted 100,000 x 300 table with `recipe` unloaded, from request
// to accepted page; and from a loader's return to patched rows, for 20 rows.
TEST_CASE("table benchmark: E1 E2 a window over the bridge", "[.benchmark][net]") {
    WideServer const server{gatedOptions(), bench::WideTableOptions{.rows = 100'000,
                                                                    .columns = 300,
                                                                    .seed = 7,
                                                                    .loadDelay = {},
                                                                    .recipePreloaded = 0.0,
                                                                    .recipeBatch = 20,
                                                                    .recipeFails = false}};
    bench::WideTableModel::recipeGate().hold();
    SessionClient client{server.url};
    morph::table::TableDescription description;
    REQUIRE_FALSE(
        glz::read<glz::opts{.error_on_unknown_keys = false}>(description, client.read("Table.wide.describe", "{}")));
    std::optional<ui::WatchHolder> watch;
    std::vector<std::vector<RowId>> events;
    auto watching =
        client.session->watchRecord("WideTableModel.wide", [&](morph::effects::RecordChange const& change) {
            std::vector<RowId> keys;
            for (auto const& key : change.keys.value_or(std::vector<glz::raw_json>{})) {
                if (auto id = morph::table::rowIdOf(key)) {
                    keys.push_back(*id);
                }
            }
            events.push_back(std::move(keys));
        });
    watching.then([&watch](ui::WatchHolder const& holder) { watch = holder; });
    REQUIRE(client.pumpUntil([&] { return watch.has_value(); }));
    // The ten leading columns, which a window asks for first, and every column of the unloaded level: a window that
    // shows none of the level has nothing to wait for.
    std::vector<std::string> columns;
    for (auto const& column : description.columns) {
        if (columns.size() < 10 || column.info.level == "recipe") {
            columns.push_back(column.info.id);
        }
    }
    // E1: each run is a window of its own, so the page is asked for and accepted from nothing; the server has the
    // sorted view after the first run.
    std::size_t rowsAccepted = 0;
    std::size_t rowsUnloaded = 0;
    auto const firstPage = morph::bench::repeat({.warmup = 1, .runs = 9}, [&] {
        morph::table::PageWindow<morph::table::GenericRow> fresh{200, 8};
        auto const asked = fresh.visible(0, 30, columns);
        REQUIRE_FALSE(asked.empty());
        auto first = morph::table::readGenericPage(client.read("Table.wide", pageBody(asked.front())), description);
        REQUIRE(first.has_value());
        REQUIRE_FALSE(first->unloadedRows.empty());  // the level is the one thing this page waits for
        rowsAccepted = first->rows.size();
        rowsUnloaded = first->unloadedRows.size();
        REQUIRE(fresh.accept(asked.front(), std::move(*first)));
    });
    std::println("| E1 | first page, request to accepted | {:.3f} ms median |",
                 morph::bench::summarize(firstPage).median);

    morph::table::PageWindow<morph::table::GenericRow> window{200, 8};
    auto const fetches = window.visible(0, 30, columns);
    REQUIRE_FALSE(fetches.empty());
    auto page = morph::table::readGenericPage(client.read("Table.wide", pageBody(fetches.front())), description);
    REQUIRE(page.has_value());
    REQUIRE(window.accept(fetches.front(), std::move(*page)));
    // The page asks for 200 rows and the loader takes 20 a call, so ten calls are queued; one starts when the last
    // returns, which leaves nine rounds that see a next call start.
    constexpr int kRounds = 9;
    std::vector<double> samples;
    std::size_t patchedRows = 0;
    for (int round = 0; round < kRounds; ++round) {
        events.clear();
        auto const calls = bench::WideTableModel::loaderCalls().size();
        bench::WideTableModel::recipeGate().release(1);
        REQUIRE(waitFor([&] { return bench::WideTableModel::loaderCalls().size() > calls; }));
        auto const returned = std::chrono::steady_clock::now();
        REQUIRE(client.pumpUntil([&] { return !events.empty(); }));
        auto const plan = window.refresh(events.front());
        if (plan.kind != morph::table::Refresh::Rows) {
            continue;
        }
        auto reply = morph::table::readGenericPage(client.read("Table.wide", keyedBody(plan.rows)), description);
        REQUIRE(reply.has_value());
        patchedRows = plan.rows.keys.size();
        static_cast<void>(window.patch(plan.rows, std::move(*reply)));
        samples.push_back(
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - returned).count());
    }
    REQUIRE_FALSE(samples.empty());
    auto const patched = morph::bench::summarize(samples);
    std::println("| E2 | loader return to patched rows, 20 rows, median / p90 | {:.3f} / {:.3f} ms |", patched.median,
                 patched.p90);
    bench::WideTableModel::recipeGate().release();
    morph::bench::Case first{"table-net", "E1 the first page of a window, request to accepted"};
    first.param("rows", 100'000).param("columns", 300);
    first.time("wall", firstPage);
    first.count("rows accepted", static_cast<double>(rowsAccepted));
    first.count("rows with an unloaded level", static_cast<double>(rowsUnloaded));
    morph::bench::Case patch{"table-net", "E2 loader return to patched rows"};
    patch.param("rows", 100'000).param("columns", 300);
    patch.time("wall", samples);
    patch.count("keys fetched per patch", static_cast<double>(patchedRows));
    patch.count("loader calls", static_cast<double>(bench::WideTableModel::loaderCalls().size()));
}
