// SPDX-License-Identifier: Apache-2.0

// The query cache's open, partial and opaque entries, and the session's read and watch that make no entry (spec
// table.md "The client's caches"; interpreter.md "Queries and the cache"). `T_Page` holds `T_Row` at `rows` beside
// an `awaiting` member that opens it and an `unloadedRows` member that makes it partial; `T_TablePage` holds `T_Row`
// opaquely, as a document query of `Table.<id>` does.
//
// Each case names the mutation it was seen to fail on.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <core/async/Cancellation.hpp>
#include <core/async/StopToken.hpp>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <format>
#include <functional>
#include <glaze/glaze.hpp>
#include <memory>
#include <morph/core/backend.hpp>
#include <morph/core/detail/result_walker.hpp>
#include <morph/core/wire.hpp>
#include <morph/table/description.hpp>
#include <morph/ui/interpreter.hpp>
#include <morph/ui/value.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "ui_interpreter_support.hpp"

namespace ui = morph::ui;
using ui::testing::Harness;

namespace {

ui::Catalog tableCatalog() {
    ui::Catalog catalog = ui::testing::corpusCatalog();
    auto const base = catalog.action;
    catalog.action = [base](std::string_view action) -> std::optional<ui::ActionInfo> {
        auto info = base(action);
        if (!info) {
            return info;
        }
        if (action == "T_Page") {
            info->records = {ui::ActionRecordInfo{.record = "T_Row",
                                                  .keyField = "code",
                                                  .paths = {"rows"},
                                                  .open = {"awaiting"},
                                                  .partial = {"unloadedRows"},
                                                  .opaque = false}};
        }
        if (action == "T_TablePage") {
            info->records = {ui::ActionRecordInfo{
                .record = "T_Row", .keyField = "code", .paths = {}, .open = {}, .partial = {}, .opaque = true}};
        }
        return info;
    };
    return catalog;
}

constexpr char const* kPageList = R"({
  "vocab": "ui/1", "id": "page",
  "models": { "sample": { "type": "Lims_SampleModel" } },
  "queries": { "page": { "model": "sample", "action": "T_Page" } },
  "view": { "kind": "text", "testId": "page", "text": { "fn": "format", "args": [ "{0}", { "query": "page" } ] } } })";

// Two queries of one table: a page and a distinct-values read.
constexpr char const* kTablePages = R"({
  "vocab": "ui/1", "id": "table",
  "models": { "sample": { "type": "Lims_SampleModel" } },
  "queries": {
    "page": { "model": "sample", "action": "T_TablePage", "body": { "obj": { "page": 0 } } },
    "distinct": { "model": "sample", "action": "T_TablePage", "body": { "obj": { "distinct": "name" } } } },
  "view": { "kind": "column", "children": [
    { "kind": "text", "testId": "page", "text": { "fn": "format", "args": [ "{0}", { "query": "page" } ] } },
    { "kind": "text", "testId": "distinct", "text": { "fn": "format", "args": [ "{0}", { "query": "distinct" } ] } } ] } })";

// One opaque query, whose reply is a generic page.
constexpr char const* kOneTablePage = R"({
  "vocab": "ui/1", "id": "one",
  "models": { "sample": { "type": "Lims_SampleModel" } },
  "queries": { "page": { "model": "sample", "action": "T_TablePage" } },
  "view": { "kind": "text", "testId": "page", "text": { "fn": "format", "args": [ "{0}", { "query": "page" } ] } } })";

morph::wire::ChangesBody changesOf(std::string record, std::vector<std::string> const& keys) {
    std::vector<glz::raw_json> raw;
    for (auto const& key : keys) {
        // NOLINTNEXTLINE(performance-inefficient-vector-operation): `raw` is a fixture list built once; sizing it first would not change what the case checks
        raw.emplace_back(key);
    }
    morph::wire::ChangesBody body;
    body.records.push_back(morph::effects::RecordChange{.record = std::move(record), .keys = std::move(raw)});
    return body;
}

std::string queryJson(ui::Screen const& screen, std::string_view query) {
    return ui::testing::readJson(screen, std::format(R"({{"query":"{}"}})", query));
}

ui::Value valueOf(std::string_view json) {
    auto parsed = ui::parseJson(json);
    REQUIRE(parsed);
    auto value = ui::valueFromJson(*parsed);
    REQUIRE(value);
    return *value;
}

}  // namespace

// Mutation: the cache ignoring `open`.
TEST_CASE("cache: an open entry is marked by a change to a key it does not hold", "[push][cache][table]") {
    Harness h{tableCatalog()};
    auto const screen = h.mount(kPageList);
    REQUIRE(h.dispatcher.calls.size() == 1);
    h.reply(0, R"({"rows":[{"code":1}],"awaiting":["recipe"],"unloadedRows":[]})");
    h.session.applyChanges(changesOf("T_Row", {"99"}));
    h.settle();
    CHECK(h.dispatcher.calls.size() == 2);  // refetched
    h.reply(1, R"({"rows":[{"code":1}],"awaiting":[],"unloadedRows":[]})");
    h.session.applyChanges(changesOf("T_Row", {"99"}));
    h.settle();
    CHECK(h.dispatcher.calls.size() == 2);  // not open any more: key 99 is not held
}

// Mutation: the cache ignoring `partial`.
TEST_CASE("cache: a partial entry is not merged into", "[push][cache][table]") {
    Harness h{tableCatalog()};
    auto const screen = h.mount(kPageList);
    h.reply(0, R"({"rows":[{"code":1,"qty":1}],"awaiting":[],"unloadedRows":[{"index":0,"levels":["recipe"]}]})");
    h.session.actionSucceeded("Lims_SampleModel", "Push_EditRow", valueOf(R"({"code":1,"qty":5})"),
                              ui::ReplyUse::Applied, "private#1");
    h.settle();
    CHECK(h.dispatcher.calls.size() == 2);  // marked and refetched
    CHECK(queryJson(*screen, "page").contains(R"("qty":1)"));
    h.reply(1, R"({"rows":[{"code":1,"qty":1}],"awaiting":[],"unloadedRows":[]})");
    h.session.actionSucceeded("Lims_SampleModel", "Push_EditRow", valueOf(R"({"code":1,"qty":5})"),
                              ui::ReplyUse::Applied, "private#1");
    h.settle();
    CHECK(h.dispatcher.calls.size() == 2);  // merged, not fetched
    CHECK(queryJson(*screen, "page").contains(R"("qty":5)"));
}

// Mutation: the cache looking for a key member in an opaque entry.
TEST_CASE("cache: an opaque entry is marked by every change and never merged", "[push][cache][table]") {
    Harness h{tableCatalog()};
    auto const screen = h.mount(kTablePages);
    REQUIRE(h.dispatcher.calls.size() == 2);
    for (std::size_t call = 0; call < 2; ++call) {
        if (h.dispatcher.calls[call].body.contains("distinct")) {
            h.reply(call, R"({"distinct":{"values":["a"]}})");
        } else {
            h.reply(call, R"({"columns":["code"],"keys":[1],"rows":[[1]],"total":1})");
        }
    }
    h.session.applyChanges(changesOf("T_Row", {"99"}));
    h.settle();
    REQUIRE(h.dispatcher.calls.size() == 4);  // both marked
    h.reply(2, R"({"columns":["code"],"keys":[1],"rows":[[1]],"total":1})");
    h.reply(3, R"({"columns":["code"],"keys":[1],"rows":[[1]],"total":1})");
    auto const before = queryJson(*screen, "page");
    h.session.actionSucceeded("Lims_SampleModel", "Push_EditRow", valueOf(R"({"code":1,"qty":5})"),
                              ui::ReplyUse::Applied, "private#1");
    h.settle();
    CHECK(h.dispatcher.calls.size() == 6);  // an updates effect only marks
    CHECK(queryJson(*screen, "page") == before);
}

// Mutation: `read` going through `acquire` (the cache grows by one).
TEST_CASE("cache: a read makes no entry", "[push][cache][table]") {
    Harness h{tableCatalog()};
    auto const channel = h.dispatcher.bind("Lims_SampleModel", morph::bridge::BindSharing::Private, "");
    auto const entries = h.session.cacheSize();
    std::optional<std::string> text;
    auto read = h.session.read(channel, "T_Page", valueOf(R"({"page":{"offset":0}})"));
    read.then([&](std::string const& reply) { text = reply; }).onError([](std::exception_ptr const&) {});
    h.settle();
    REQUIRE(h.dispatcher.calls.size() == 1);
    CHECK(h.dispatcher.calls[0].action == "T_Page");
    CHECK(h.dispatcher.calls[0].body == R"({"page":{"offset":0}})");
    std::string const reply = R"({"rows":[ {"code":1} ],"awaiting":[]})";
    h.reply(0, reply);
    CHECK(text == reply);
    CHECK(h.session.cacheSize() == entries);

    // NOLINTNEXTLINE(misc-const-correctness): request_stop is const on libstdc++ only; the standard declares it non-const.
    ::core::async::StopSource stop;
    bool cancelled = false;
    bool resolved = false;
    auto stopped = h.session.read(channel, "T_Page", valueOf("{}"), stop.get_token());
    stopped.then([&](std::string const&) { resolved = true; }).onError([&](std::exception_ptr const& error) {
        try {
            std::rethrow_exception(error);
        } catch (core::async::OperationCancelled const&) {
            cancelled = true;
            // NOLINTNEXTLINE(bugprone-empty-catch): the case asserts `cancelled` for the cancellation and ignores any other error, which `resolved` and `cancelled` stay false for
        } catch (...) {
        }
    });
    h.settle();
    REQUIRE(h.dispatcher.calls.size() == 2);
    CHECK(h.dispatcher.calls[1].options.stop.stop_possible());
    stop.request_stop();
    h.settle();
    CHECK(cancelled);
    h.reply(1, reply);
    CHECK_FALSE(resolved);
    CHECK(h.session.cacheSize() == entries);
}

// Mutation: `read` parsing the reply through `valueFromJson` and resolving with `canonicalJson` of the result (the
// completion fails: a number with a fraction is refused).
TEST_CASE("cache: a read's text keeps a fractional number", "[push][cache][table]") {
    Harness h{tableCatalog()};
    auto const channel = h.dispatcher.bind("Lims_SampleModel", morph::bridge::BindSharing::Private, "");
    morph::table::TableDescription description;
    description.columns.push_back(morph::table::TableColumn{});
    description.columns.back().info = morph::table::ColumnInfo{.id = "n", .kind = morph::table::ColumnKind::Number};
    morph::table::GenericPage page;
    page.columns = {"n"};
    page.keys = {morph::table::RowId{std::int64_t{1}}};
    page.rows = {{morph::table::Cell{2.5}}};
    page.total = 1;
    auto const written = glz::write_json(page);
    REQUIRE(written.has_value());
    std::optional<std::string> text;
    bool failed = false;
    auto read = h.session.read(channel, "T_Page", valueOf("{}"));
    read.then([&](std::string const& reply) { text = reply; }).onError([&](std::exception_ptr const&) {
        failed = true;
    });
    h.settle();
    h.reply(0, *written);
    CHECK_FALSE(failed);
    REQUIRE(text.has_value());
    auto const decoded = morph::table::readGenericPage(*text, description);
    REQUIRE(decoded.has_value());
    REQUIRE(decoded->rows.size() == 1);
    REQUIRE(std::holds_alternative<double>(decoded->rows[0][0]));
    CHECK(std::get<double>(decoded->rows[0][0]) == 2.5);
}

// Mutations: holders not counted in the watch set; the registration released when the first copy dies (the
// `unwatch` goes out while a copy lives).
TEST_CASE("cache: a watch without an entry joins the watch set", "[push][cache][table]") {
    Harness h{tableCatalog(), true};
    std::vector<std::optional<std::vector<glz::raw_json>>> heard;
    std::optional<ui::WatchHolder> copy;
    {
        auto watching = h.session.watchRecord(
            "T_Row", [&](morph::effects::RecordChange const& change) { heard.push_back(change.keys); });
        watching.then([&](ui::WatchHolder const& holder) { copy = holder; });
        h.settle();
    }
    h.settle();
    REQUIRE(copy.has_value());
    REQUIRE(h.watches.size() == 1);
    CHECK(h.watches[0].kind == "watch");
    CHECK(h.watches[0].body.contains("T_Row"));
    auto const names = [&] {
        auto const set = h.session.watchSet();
        return std::ranges::find(set.records, "T_Row") != set.records.end();
    };
    CHECK(names());

    h.session.deliverEvent(morph::wire::EventBody{.topic = std::string{morph::wire::kResyncTopic}, .payload = {}});
    h.settle();
    REQUIRE(heard.size() == 1);
    CHECK_FALSE(heard[0].has_value());
    h.session.applyChanges(changesOf("T_Row", {"7", "8"}));
    h.settle();
    REQUIRE(heard.size() == 2);
    REQUIRE(heard[1].has_value());
    CHECK(heard[1]->size() == 2);

    auto second = copy;
    copy.reset();
    h.settle();
    CHECK(names());
    auto const unwatches = [&] {
        return std::ranges::count_if(h.watches, [](auto const& sent) { return sent.kind == "unwatch"; });
    };
    CHECK(unwatches() == 0);
    second.reset();
    h.settle();
    CHECK_FALSE(names());
    CHECK(unwatches() == 1);
}

// Mutations: `settleReply` using `valueFromJson` for every entry (the opaque entry is in error); the table-aware
// decode used for every entry (the `T_Page` entry settles); the fraction written by `std::format("{}")`, which
// spells 0.0001 as `1e-04` (the cell is that text, not a decimal).
TEST_CASE("cache: an opaque entry keeps a fractional number", "[push][cache][table]") {
    constexpr char const* kReply =
        R"({"revision":"r","columns":["n","big","i","small","quarter"],"keys":[1],"rows":[[2.5,1e300,7,0.0001,0.00025]],"total":1,"totalKind":"exact","offset":0})";
    {
        Harness h{tableCatalog()};
        auto const screen = h.mount(kOneTablePage);
        h.reply(0, kReply);
        auto const shown = queryJson(*screen, "page");
        INFO(shown);
        // The shown value is read back with the strict reader: its decimals are exact objects, its text is text.
        auto parsed = ui::parseJson(shown);
        REQUIRE(parsed);
        auto value = ui::valueFromJson(*parsed);
        REQUIRE(value.has_value());
        auto const* const page = value->asRecord();
        REQUIRE(page != nullptr);
        auto const* const rows = page->at("rows").asList();
        REQUIRE(rows != nullptr);
        auto const* const row = rows->at(0).asList();
        REQUIRE(row != nullptr);
        // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): `decimalAt(at, expected, places)`: a column index, the expected value and the decimal places read differently at each call, and a swap would fail the lambda's own checks
        auto const decimalAt = [&](std::size_t at, double expected, std::uint32_t places) {
            INFO("cell " << at);
            auto const* const decimal = row->at(at).asDecimal();
            REQUIRE(decimal != nullptr);
            CHECK(std::abs(decimal->value.toDouble() - expected) < 1e-12);
            CHECK(decimal->value.getDecimalPlaces().value == places);
        };
        decimalAt(0, 2.5, 1);
        decimalAt(3, 0.0001, 4);
        decimalAt(4, 0.00025, 5);
        REQUIRE(row->at(1).asString() != nullptr);
        CHECK(*row->at(1).asString() == std::format("{}", 1e300));
        REQUIRE(row->at(2).asInt() != nullptr);
        CHECK(*row->at(2).asInt() == 7);
    }
    {
        Harness h{tableCatalog()};
        auto const screen = h.mount(kPageList);
        h.reply(0, kReply);
        CHECK(queryJson(*screen, "page") == "null");
        CHECK(ui::testing::readJson(*screen, R"({"error":"page"})") == R"("This could not be completed.")");
    }
}

namespace cache_walk {

struct WalkRow {
    std::int64_t code = 0;
};

struct Wrapped {
    morph::table::Page<WalkRow> page;
};

}  // namespace cache_walk

// Mutation: the walk recording no holder (resolution gives the record no open or partial member).
TEST_CASE("cache: a page declares its open and partial members to the result walk", "[push][cache][table]") {
    auto const holders = morph::model::detail::walkHolders<cache_walk::Wrapped>();
    REQUIRE(holders.size() == 1);
    CHECK(holders[0].path == "page");
    CHECK(holders[0].open == std::vector<std::string>{"awaiting", "distinct"});
    CHECK(holders[0].partial == "unloadedRows");
}

namespace {

// One query whose action returns `T_Row`, so its entry is watched.
constexpr char const* kWatchedRows = R"({
  "vocab": "ui/1", "id": "rows",
  "models": { "sample": { "type": "Lims_SampleModel" } },
  "queries": { "rows": { "model": "sample", "action": "Push_ListRows" } },
  "view": { "kind": "text", "testId": "count", "text": { "fn": "format", "args": [ "{0}", { "query": "rows" } ] } } })";

constexpr char const* kWatchedTwoRows = R"([{"code":"a","name":"x"},{"code":"b","name":"y"}])";

}  // namespace

// Mutation: leave `refetchAfter` alone on a failure (the second fetch is never sent).
TEST_CASE("fetch_failing_after_reconnected_still_refetches_once", "[ui][interpreter][cache]") {
    Harness h{true};
    auto screen = h.mount(kWatchedRows);
    REQUIRE(h.dispatcher.count("Push_ListRows") == 1);
    // The fetch in flight may fail on the very connection the reconnect replaced: it is still owed a fetch.
    h.session.reconnected();
    h.settle();
    h.fail(0);
    REQUIRE(h.dispatcher.count("Push_ListRows") == 2);
    h.reply(1, kWatchedTwoRows);
    CHECK(h.dispatcher.count("Push_ListRows") == 2);
}

// Mutation: forget the failed watch's topics (no second watch goes out).
TEST_CASE("failed_watch_is_asked_for_again_at_the_next_read", "[ui][interpreter][cache]") {
    Harness h{true};
    h.watchFailure = "rate limited";
    auto screen = h.mount(kWatchedRows);
    REQUIRE(h.watches.size() == 1);
    h.reply(0, kWatchedTwoRows);
    h.watchFailure.reset();
    // The next read sends the watch first, as every read does.
    h.session.backendChanged("primary");
    h.settle();
    REQUIRE(h.dispatcher.count("Push_ListRows") == 2);
    REQUIRE(h.watches.size() == 2);
    CHECK(h.watches.back().kind == "watch");
    // A lost request may have left the server with any set, so the whole set goes again.
    CHECK(h.watches.back().body == R"({"records":["T_Row"],"instances":[],"replace":true})");
    CHECK(h.watches.back().callsBefore == 1);
}

// Mutation: the answer of a watch reaching the session only once a read has made its registry -> the failure is not
// heard, the watch is never asked for again and `held` is never told.
TEST_CASE("an_extra_watch_that_fails_before_the_first_read_is_asked_for_again", "[ui][interpreter][cache]") {
    Harness h{true};
    int told = 0;
    h.watchFailure = "the network failed";
    h.session.addExtraWatch("T_Extra", [&told] { ++told; });
    h.settle();
    REQUIRE(h.watches.size() == 1);
    CHECK(told == 0);
    h.watchFailure.reset();
    auto screen = h.mount(kWatchedRows);
    h.settle();
    REQUIRE(h.watches.size() == 2);
    CHECK(h.watches.back().body == R"({"records":["T_Extra","T_Row"],"instances":[],"replace":false})");
    CHECK(told == 1);
}

// Mutation: leave the unwatches of `clear` queued (the next mount cancels one and sends no watch).
TEST_CASE("clear_sends_its_unwatches_so_the_next_read_watches_again", "[ui][interpreter][cache]") {
    Harness h{true};
    {
        auto screen = h.mount(kWatchedRows);
        h.reply(0, kWatchedTwoRows);
        REQUIRE(h.watches.size() == 1);
        h.session.clear();
        h.settle();
    }
    auto again = h.mount(kWatchedRows);
    REQUIRE(h.watches.size() >= 2);
    CHECK(h.watches.back().kind == "watch");
    CHECK(h.watches.back().body == R"({"records":["T_Row"],"instances":[],"replace":false})");
}

namespace {

// One query over a shared instance of a stateless model, so two screens share its entry and its fetch.
constexpr char const* kSharedRead = R"({
  "vocab": "ui/1", "id": "shared",
  "models": { "c": { "type": "Lims_ClientModel", "instance": "shared" } },
  "queries": { "rows": { "model": "c", "action": "Lims_ClientList" } },
  "view": { "kind": "column", "children": [
    { "kind": "text", "testId": "count", "text": { "fn": "format", "args": [ "{0}", { "query": "rows" } ] } },
    { "kind": "text", "testId": "failure", "text": { "fn": "coalesce", "args": [ { "error": "rows" }, "-" ] } } ] } })";

}  // namespace

// Mutation: settle a closed channel's failure as the read's (the other screen shows the error and nothing fetches).
TEST_CASE("a_shared_fetch_whose_channel_closed_fetches_again_through_a_mounted_query", "[ui][interpreter][cache]") {
    Harness h;
    auto first = h.mount(kSharedRead);
    auto second = h.mount(kSharedRead);
    REQUIRE(h.dispatcher.count("Lims_ClientList") == 1);
    first.reset();
    h.failWith(0, std::make_exception_ptr(morph::backend::HandlerDestroyedError{}));
    REQUIRE(h.dispatcher.count("Lims_ClientList") == 2);
    h.reply(1, "[1]");
    CHECK(ui::testing::readJson(*second, R"({"error": "rows"})") == "null");
    CHECK(ui::testing::readJson(*second, R"({"query": "rows"})") == "[1]");
}

// Mutation: send the whole set as it is in Session::sendWatch (the server's reader refuses it for one long name).
TEST_CASE("a_topic_past_the_servers_bounds_is_left_out_of_the_watch_set", "[ui][interpreter][cache]") {
    Harness h{true};
    std::string const tooLong(morph::wire::kMaxTopicNameBytes + 1, 'r');
    h.session.addExtraWatch("T_Row");
    // Alone, the long topic is not sent at all.
    std::size_t const before = h.watches.size();
    h.session.addExtraWatch(tooLong);
    CHECK(h.watches.size() == before);
    h.session.reconnected();
    h.settle();
    REQUIRE_FALSE(h.watches.empty());
    auto const read = morph::wire::readWatchBody(h.watches.back().body);
    REQUIRE(read.has_value());
    CHECK(read->replace);
    CHECK(read->records == std::vector<std::string>{"T_Row"});
    // The limit itself is sent.
    std::string const atLimit(morph::wire::kMaxTopicNameBytes, 's');
    h.session.addExtraWatch(atLimit);
    REQUIRE(morph::wire::readWatchBody(h.watches.back().body).has_value());
    CHECK(morph::wire::readWatchBody(h.watches.back().body)->records == std::vector<std::string>{atLimit});
}

// Mutation: at the end of the path follow only a map's rows and lists in keyedRowsAt and patchKeyedMembers (the row in
// the inner map keeps its old name, as core reported its key).
TEST_CASE("an_updates_reply_patches_a_row_in_a_map_of_maps_at_the_end_of_its_path", "[ui][interpreter][cache]") {
    Harness h;
    auto screen = h.mount(R"({
      "vocab": "ui/1", "id": "header",
      "models": { "sample": { "type": "Lims_SampleModel" } },
      "queries": { "head": { "model": "sample", "action": "Push_Header" } },
      "view": { "kind": "text", "text": "x" } })");
    REQUIRE(h.dispatcher.count("Push_Header") == 1);
    h.reply(0, R"({"header":{"rows":{"g":{"h":{"code":"b","name":"y"}},"k":{"code":"a","name":"x"}}}})");
    h.session.actionSucceeded("Lims_SampleModel", "Push_EditRow", valueOf(R"({"code":"b","name":"z"})"),
                              ui::ReplyUse::Applied, "private#1");
    h.settle();
    CHECK(ui::testing::readJson(*screen, R"({"query": "head"})") ==
          R"({"header":{"rows":{"g":{"h":{"code":"b","name":"z"}},"k":{"code":"a","name":"x"}}}})");
    CHECK(h.dispatcher.count("Push_Header") == 1);
}

// Mutation: any record with a member of the key's name is a row (the entry named `code` is taken for the row's key,
// and neither row is patched).
TEST_CASE("an_updates_reply_patches_rows_in_a_map_with_an_entry_named_like_the_key_field",
          "[ui][interpreter][cache]") {
    Harness h;
    auto screen = h.mount(R"({
      "vocab": "ui/1", "id": "header",
      "models": { "sample": { "type": "Lims_SampleModel" } },
      "queries": { "head": { "model": "sample", "action": "Push_Header" } },
      "view": { "kind": "text", "text": "x" } })");
    REQUIRE(h.dispatcher.count("Push_Header") == 1);
    h.reply(0, R"({"header":{"rows":{"code":{"code":"b","name":"y"},"k":{"code":"a","name":"x"}}}})");
    h.session.actionSucceeded("Lims_SampleModel", "Push_EditRow", valueOf(R"({"code":"b","name":"z"})"),
                              ui::ReplyUse::Applied, "private#1");
    h.session.actionSucceeded("Lims_SampleModel", "Push_EditRow", valueOf(R"({"code":"a","name":"w"})"),
                              ui::ReplyUse::Applied, "private#1");
    h.settle();
    CHECK(ui::testing::readJson(*screen, R"({"query": "head"})") ==
          R"({"header":{"rows":{"code":{"code":"b","name":"z"},"k":{"code":"a","name":"w"}}}})");
    CHECK(h.dispatcher.count("Push_Header") == 1);
}
