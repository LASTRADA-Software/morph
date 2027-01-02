// SPDX-License-Identifier: Apache-2.0

// What the query cache reads again while several runs that change one instance are on their way (spec
// interpreter.md, "Several runs in a row read once"): their replies mark, and the last one reads.
//
// Each case names the mutation it was seen to fail on.

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cstddef>
#include <format>
#include <functional>
#include <memory>
#include <morph/core/wire.hpp>
#include <morph/reactive/testing/manual_scheduler.hpp>
#include <morph/ui/interpreter.hpp>
#include <morph/ui/refetch_hold.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ui_interpreter_support.hpp"

namespace ui = morph::ui;
using std::chrono::milliseconds;
using ui::testing::Harness;

namespace {

// The corpus catalog, and `Push_Enter`: an entry whose reply carries the row it changed, and which changes more of its
// instance than that row.
ui::Catalog entryCatalog() {
    ui::Catalog catalog = ui::testing::corpusCatalog();
    catalog.action = [base = catalog.action](std::string_view action) -> std::optional<ui::ActionInfo> {
        auto info = base(action);
        if (info && action == "Push_Enter") {
            info->effects =
                std::vector<ui::ActionEffect>{ui::ActionEffect{.kind = "updates", .record = "T_Row"},
                                              ui::ActionEffect{.kind = "changesInstance", .record = std::nullopt}};
            info->records = {ui::ActionRecordInfo{.record = "T_Row", .keyField = "code", .paths = {""}}};
        }
        return info;
    };
    return catalog;
}

// Three queries of `sample`, one of `other`, and every way an entry of `sample` is sent. @p concurrency is the
// mutation's.
std::string page(std::string_view concurrency = "parallel") {
    return std::format(R"({{
      "vocab": "ui/1", "id": "entries",
      "state": {{ "more": {{ "type": "bool", "init": false }} }},
      "models": {{ "sample": {{ "type": "Lims_SampleModel", "instance": "private" }},
                   "other": {{ "type": "Lims_SampleModel", "instance": "private" }} }},
      "queries": {{ "rows": {{ "model": "sample", "action": "Push_Rows" }},
                    "info": {{ "model": "sample", "action": "Lims_Info" }},
                    "sums": {{ "model": "sample", "action": "Lims_Sums" }},
                    "late": {{ "model": "sample", "action": "Lims_Late", "when": {{ "ref": "more" }} }},
                    "away": {{ "model": "other", "action": "Lims_Away" }} }},
      "mutations": {{ "enter": {{ "model": "sample", "action": "Push_Enter", "concurrency": "{}" }},
                      "elsewhere": {{ "model": "other", "action": "Push_Reset" }} }},
      "view": {{ "kind": "column", "children": [
        {{ "kind": "button", "testId": "enter", "label": "e", "onClick": {{ "run": "enter" }} }},
        {{ "kind": "button", "testId": "elsewhere", "label": "o", "onClick": {{ "run": "elsewhere" }} }},
        {{ "kind": "button", "testId": "read", "label": "r", "onClick": {{ "refetch": "info" }} }},
        {{ "kind": "button", "testId": "more", "label": "m", "onClick": {{ "set": "more", "value": true }} }},
        {{ "kind": "text", "text": {{ "fn": "format", "args": [ "{{0}} {{1}} {{2}} {{3}} {{4}}", {{ "query": "rows" }},
            {{ "query": "info" }}, {{ "query": "sums" }}, {{ "query": "late" }}, {{ "query": "away" }} ] }} }} ] }} }})",
                       concurrency);
}

void press(Harness& h, std::string_view testId) {
    h.backend.click(h.byTestId("Button", testId));
    h.settle();
}

// The reads of `sample` sent so far.
std::size_t reads(Harness const& h) {
    return h.dispatcher.count("Push_Rows") + h.dispatcher.count("Lims_Info") + h.dispatcher.count("Lims_Sums");
}

// Answers every read still open.
void answerReads(Harness& h) {
    for (std::size_t at = 0; at < h.dispatcher.calls.size(); ++at) {
        auto const& call = h.dispatcher.calls.at(at);
        if (!call.answered && (call.action == "Push_Rows" || call.action.starts_with("Lims_"))) {
            h.reply(at, call.action == "Push_Rows" ? R"([{"code":"a","name":"old"}])" : R"({"name":"x"})");
        }
    }
}

// The open calls of an action, oldest first.
std::vector<std::size_t> open(Harness const& h, std::string_view action) {
    std::vector<std::size_t> out;
    for (std::size_t at = 0; at < h.dispatcher.calls.size(); ++at) {
        if (h.dispatcher.calls.at(at).action == action && !h.dispatcher.calls.at(at).answered) {
            out.push_back(at);
        }
    }
    return out;
}

// Mounts the page with its first reads answered: three reads of `sample`.
std::unique_ptr<ui::Screen> mountRead(Harness& h, std::string_view text) {
    auto screen = h.mount(text);
    answerReads(h);
    REQUIRE(reads(h) == 3);
    return screen;
}

constexpr char const* kEntered = R"({"code":"a","name":"new"})";

std::string rowsOf(ui::Screen const& screen) { return ui::testing::readJson(screen, R"({"query":"rows"})"); }

bool pending(ui::Screen const& screen, std::string_view query = "info") {
    return ui::testing::readJson(screen, R"({"pending":")" + std::string{query} + R"("})") == "true";
}

}  // namespace

// Mutation: a single run that waits for the bound.
TEST_CASE("query hold: one entry reads each query of its instance once, as its reply comes", "[push][cache][hold]") {
    Harness h{entryCatalog()};
    auto const screen = mountRead(h, page());
    press(h, "enter");
    CHECK(reads(h) == 3);
    h.reply(h.dispatcher.last("Push_Enter"), kEntered);
    CHECK(reads(h) == 6);
    answerReads(h);
    h.advance(milliseconds{5000});
    CHECK(reads(h) == 6);
}

// Mutations: refetch at each reply (18 reads and not 6); end the wait on a success only (no read after a failure);
// let a run that waits in the queue hold nothing (serial).
TEST_CASE("query hold: five entries in a row read once, after the last answer", "[push][cache][hold]") {
    for (std::string const concurrency : {"parallel", "latest", "serial"}) {
        for (bool const lastFails : {false, true}) {
            CAPTURE(concurrency, lastFails);
            Harness h{entryCatalog()};
            auto const screen = mountRead(h, page(concurrency));
            for (int entry = 0; entry < 5; ++entry) {
                press(h, "enter");
            }
            for (int entry = 0; entry < 5; ++entry) {
                CHECK(reads(h) == 3);
                auto const waiting = open(h, "Push_Enter");
                REQUIRE_FALSE(waiting.empty());
                if (entry == 4 && lastFails) {
                    h.fail(waiting.front());
                } else {
                    h.reply(waiting.front(), kEntered);
                }
                // A read sent early would be answered before the next reply, and the next reply would send another.
                if (entry < 4) {
                    answerReads(h);
                }
            }
            CHECK(reads(h) == 6);
        }
    }
}

// Mutation: read on the end of the wait whether anything was marked or not.
TEST_CASE("query hold: entries that all failed read nothing", "[push][cache][hold]") {
    Harness h{entryCatalog()};
    auto const screen = mountRead(h, page());
    press(h, "enter");
    press(h, "enter");
    for (std::size_t const call : open(h, "Push_Enter")) {
        h.fail(call, "denied");
    }
    h.advance(milliseconds{5000});
    CHECK(reads(h) == 3);
}

// Mutations: no bound (no read while entries go on); the bound counted anew from each run.
TEST_CASE("query hold: entries without a pause still read every `queryHold`", "[push][cache][hold]") {
    Harness h{entryCatalog()};
    auto const screen = mountRead(h, page());
    press(h, "enter");
    // An entry each 150 ms, and the one before it answered once the next is on its way.
    for (int entry = 0; entry < 3; ++entry) {
        h.advance(milliseconds{150});
        press(h, "enter");
        h.reply(open(h, "Push_Enter").front(), kEntered);
    }
    h.advance(milliseconds{149});
    CHECK(reads(h) == 3);
    h.advance(milliseconds{1});
    CHECK(reads(h) == 6);
    answerReads(h);
    // The run that was out when the wait ran out holds nothing any more; the next one starts a wait of its own.
    press(h, "enter");
    h.reply(open(h, "Push_Enter").front(), kEntered);
    h.advance(milliseconds{599});
    CHECK(reads(h) == 6);
    h.advance(milliseconds{1});
    CHECK(reads(h) == 9);
}

// Mutations: hold `refetch` back; keep what a fetch by hand brought marked, so that it is read twice.
TEST_CASE("query hold: a query started by hand, or mounted meanwhile, reads at once", "[push][cache][hold]") {
    Harness h{entryCatalog()};
    auto const screen = mountRead(h, page());
    press(h, "enter");
    press(h, "enter");
    h.reply(open(h, "Push_Enter").front(), kEntered);
    REQUIRE(h.dispatcher.count("Lims_Info") == 1);
    press(h, "read");
    CHECK(h.dispatcher.count("Lims_Info") == 2);
    press(h, "more");
    CHECK(h.dispatcher.count("Lims_Late") == 1);
    answerReads(h);
    // The second entry fails: what was read since the first is up to date, and only the others are read.
    h.fail(open(h, "Push_Enter").front());
    CHECK(h.dispatcher.count("Lims_Info") == 2);
    CHECK(h.dispatcher.count("Lims_Late") == 1);
    CHECK(h.dispatcher.count("Lims_Sums") == 2);
}

// Mutations: hold the reply's own rows back; hold the read that follows a patch a fetch in flight settled over (the
// row goes back to its old name until the last answer).
TEST_CASE("query hold: what a reply carries is shown at once", "[push][cache][hold]") {
    Harness h{entryCatalog()};
    auto const screen = mountRead(h, page());
    press(h, "enter");
    press(h, "enter");
    SECTION("over a value at rest") {
        h.reply(open(h, "Push_Enter").front(), kEntered);
        CHECK(rowsOf(*screen) == R"([{"code":"a","name":"new"}])");
        CHECK(h.dispatcher.count("Push_Rows") == 1);
    }
    SECTION("and a read that settles over it is made again at once") {
        h.session.reconnected();
        h.settle();
        REQUIRE(h.dispatcher.count("Push_Rows") == 2);
        press(h, "enter");
        h.reply(open(h, "Push_Enter").front(), kEntered);
        answerReads(h);
        CHECK(h.dispatcher.count("Push_Rows") == 3);
        // Nothing was patched in `info`: its value is newer than the one before, and its read waits.
        CHECK(h.dispatcher.count("Lims_Info") == 2);
    }
}

// Mutation: one wait for the whole session.
TEST_CASE("query hold: instances do not wait for each other", "[push][cache][hold]") {
    Harness h{entryCatalog()};
    auto const screen = mountRead(h, page());
    press(h, "enter");
    press(h, "elsewhere");
    REQUIRE(h.dispatcher.count("Lims_Away") == 1);
    h.reply(open(h, "Push_Reset").front(), "null");
    CHECK(h.dispatcher.count("Lims_Away") == 2);
    CHECK(reads(h) == 3);
}

// Mutation: a server's event for the instance, which its own connection hears too, read at once.
TEST_CASE("query hold: a change event of the instance only marks meanwhile", "[push][cache][hold]") {
    Harness h{entryCatalog()};
    auto const screen = mountRead(h, page());
    press(h, "enter");
    morph::wire::ChangesBody changes;
    changes.instances.push_back(
        morph::wire::InstanceTopic{.modelType = "Lims_SampleModel", .primary = {}, .instance = 1});
    h.session.applyChanges(changes);
    h.settle();
    CHECK(reads(h) == 3);
    h.reply(open(h, "Push_Enter").front(), kEntered);
    CHECK(reads(h) == 6);
}

// Mutations: keep the wait over a reconnect, or over a backend switch.
TEST_CASE("query hold: a connection made again reads at once, and leaves nothing marked", "[push][cache][hold]") {
    Harness h{entryCatalog()};
    auto const screen = mountRead(h, page());
    press(h, "enter");
    press(h, "enter");
    h.reply(open(h, "Push_Enter").front(), kEntered);
    REQUIRE(reads(h) == 3);
    SECTION("after a reconnect") { h.session.reconnected(); }
    SECTION("after a backend switch") { h.session.backendChanged("other"); }
    h.settle();
    CHECK(reads(h) == 6);
    answerReads(h);
    // The call the lost connection never answered holds nothing, neither these reads nor a later entry's.
    press(h, "enter");
    h.reply(h.dispatcher.last("Push_Enter"), kEntered);
    CHECK(reads(h) == 9);
    answerReads(h);
    h.advance(milliseconds{5000});
    CHECK(reads(h) == 9);
}

// Mutation: count on the answer alone, without the bound.
TEST_CASE("query hold: an entry that is never answered leaves nothing marked", "[push][cache][hold]") {
    Harness h{entryCatalog()};
    auto const screen = mountRead(h, page());
    press(h, "enter");
    press(h, "enter");
    h.reply(open(h, "Push_Enter").front(), kEntered);
    h.advance(milliseconds{600});
    CHECK(reads(h) == 6);
}

// What a page that drops its draft once its run is answered and nothing is pending relies on: taking the old record
// then, it would write it back with the next entry. A read is under way as run A is answered, while run B holds.
// Mutations: let only the fetch in flight count as pending (the old record passes for the newest); leave an entry
// pending whose hold ended.
TEST_CASE("query hold: a query stays pending from the mark until the newest value is there", "[push][cache][hold]") {
    Harness h{entryCatalog()};
    auto const screen = mountRead(h, page());
    press(h, "read");
    std::size_t const early = h.dispatcher.last("Lims_Info");
    press(h, "enter");
    press(h, "enter");
    REQUIRE(reads(h) == 4);
    h.reply(open(h, "Push_Enter").front(), kEntered);
    // No read was under way for this one, so nothing but the mark makes it pending.
    CHECK(pending(*screen, "sums"));
    h.reply(early, R"({"name":"before A"})");
    CHECK(reads(h) == 4);
    CHECK(ui::testing::readJson(*screen, R"({"query":"info"})").contains("before A"));
    CHECK(pending(*screen));
    // A query of another instance was not marked.
    CHECK_FALSE(pending(*screen, "away"));
    SECTION("the last run is answered") { h.reply(open(h, "Push_Enter").front(), kEntered); }
    SECTION("the last run fails") { h.fail(open(h, "Push_Enter").front()); }
    SECTION("the connection was lost") { h.session.reconnected(); }
    SECTION("the backend is switched") { h.session.backendChanged("other"); }
    SECTION("the wait runs out with the run still on its way") {
        h.advance(milliseconds{599});
        CHECK(reads(h) == 4);
        CHECK(pending(*screen));
        h.advance(milliseconds{1});
    }
    h.settle();
    CHECK(reads(h) == 7);
    CHECK(pending(*screen));
    answerReads(h);
    CHECK_FALSE(pending(*screen));
    CHECK_FALSE(pending(*screen, "sums"));
    CHECK(ui::testing::readJson(*screen, R"({"query":"info"})").contains("x"));
}

// Mutations: take an entry that is only owed a read for one being fetched, in `refreshEvery` and in a query that
// mounts (each would read nothing until the hold ends).
TEST_CASE("query hold: an owed read keeps no other read away", "[push][cache][hold]") {
    Harness h{entryCatalog()};
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "owed",
      "state": { "first": { "type": "bool", "init": true }, "second": { "type": "bool", "init": false } },
      "models": { "sample": { "type": "Lims_SampleModel", "instance": "private" } },
      "queries": { "ticking": { "model": "sample", "action": "Lims_Sums", "refreshEvery": 300 },
                   "one": { "model": "sample", "action": "Lims_Info", "when": { "ref": "first" } },
                   "two": { "model": "sample", "action": "Lims_Info", "when": { "ref": "second" } } },
      "mutations": { "enter": { "model": "sample", "action": "Push_Enter", "concurrency": "parallel" } },
      "view": { "kind": "column", "children": [
        { "kind": "button", "testId": "enter", "label": "e", "onClick": { "run": "enter" } },
        { "kind": "button", "testId": "leave", "label": "l", "onClick": { "set": "first", "value": false } },
        { "kind": "button", "testId": "join", "label": "j", "onClick": { "set": "second", "value": true } },
        { "kind": "text", "text": { "fn": "format", "args": [ "{0} {1} {2}", { "query": "ticking" },
            { "query": "one" }, { "query": "two" } ] } } ] } })");
    answerReads(h);
    press(h, "enter");
    press(h, "enter");
    h.reply(open(h, "Push_Enter").front(), kEntered);
    REQUIRE(h.dispatcher.count("Lims_Info") == 1);
    REQUIRE(h.dispatcher.count("Lims_Sums") == 1);
    SECTION("`refreshEvery` reads at its time") {
        h.advance(milliseconds{300});
        CHECK(h.dispatcher.count("Lims_Sums") == 2);
    }
    SECTION("a query that mounts reads at once") {
        press(h, "join");
        CHECK(h.dispatcher.count("Lims_Info") == 2);
        CHECK(pending(*screen, "two"));
        answerReads(h);
        CHECK_FALSE(pending(*screen, "one"));
        CHECK_FALSE(pending(*screen, "two"));
    }
    SECTION("an entry no query reads any more is pending no longer") {
        press(h, "leave");
        h.fail(open(h, "Push_Enter").front());
        CHECK(h.dispatcher.count("Lims_Info") == 1);
        press(h, "join");
        CHECK(h.dispatcher.count("Lims_Info") == 2);
        answerReads(h);
        CHECK_FALSE(pending(*screen, "two"));
    }
}

// Nothing could bound a hold without a scheduler, and a bound of zero turns holding off.
// Mutation: hold whatever `queryHold` says.
TEST_CASE("query hold: a session without a scheduler, or with no time to wait, reads at each reply",
          "[push][cache][hold]") {
    bool const scheduled = GENERATE(false, true);
    CAPTURE(scheduled);
    Harness h{entryCatalog()};
    ui::SessionOptions options{.catalog = h.catalog};
    if (scheduled) {
        options.scheduler = h.session.options().scheduler;
        options.queryHold = milliseconds{0};
    }
    ui::Session session{h.runtime, options};
    ui::Interpreter interpreter{session, h.dispatcher, ui::InterpreterOptions{.host = &h.host}};
    auto const screen = interpreter.mount(ui::testing::loadOrFail(page(), h.catalog), {}, h.backend);
    REQUIRE(screen);
    h.settle();
    answerReads(h);
    press(h, "enter");
    press(h, "enter");
    h.reply(open(h, "Push_Enter").front(), kEntered);
    CHECK(reads(h) == 6);
}

// Mutations: let an edit that waits for the save in flight hold nothing (a read after each save); keep the hold of an
// edit that is taken back (the read waits for the bound).
TEST_CASE("query hold: an automatic form's waiting edit keeps the reads back", "[push][cache][hold]") {
    Harness h{entryCatalog()};
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "autoForm",
      "models": { "sample": { "type": "Lims_SampleModel", "instance": "private" } },
      "queries": { "info": { "model": "sample", "action": "Lims_Info" } },
      "view": { "kind": "column", "children": [
        { "kind": "form", "id": "f", "model": "sample", "action": "Push_ResetForm", "submit": "auto" },
        { "kind": "text", "text": { "fn": "format", "args": [ "{0}", { "query": "info" } ] } } ] } })");
    answerReads(h);
    // A form that may be empty is sent as it mounts.
    h.reply(h.dispatcher.last("Push_ResetForm"), "{}");
    answerReads(h);
    std::size_t const read = h.dispatcher.count("Lims_Info");
    int const input = h.byTestId("TextInput", "field_note");
    h.backend.edit(input, "a");
    h.settle();
    REQUIRE(h.dispatcher.count("Push_ResetForm") == 2);
    h.backend.edit(input, "ab");
    h.settle();
    SECTION("until it is saved too") {
        h.reply(h.dispatcher.last("Push_ResetForm"), "{}");
        REQUIRE(h.dispatcher.count("Push_ResetForm") == 3);
        CHECK(h.dispatcher.count("Lims_Info") == read);
        h.reply(h.dispatcher.last("Push_ResetForm"), "{}");
        CHECK(h.dispatcher.count("Lims_Info") == read + 1);
    }
    SECTION("until it is taken back") {
        h.backend.edit(input, "a");
        h.settle();
        h.reply(h.dispatcher.last("Push_ResetForm"), "{}");
        REQUIRE(h.dispatcher.count("Push_ResetForm") == 2);
        CHECK(h.dispatcher.count("Lims_Info") == read + 1);
    }
}

// The form's own save is answered while a read sent before it is under way and another run holds: that read brings the
// record from before the save, and a form that took it would write it back with its next save.
// Mutation: follow whatever value the query shows.
TEST_CASE("query hold: a form does not take the record from before its own save", "[push][cache][hold]") {
    Harness h{entryCatalog()};
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "followingForm",
      "models": { "sample": { "type": "Lims_SampleModel", "instance": "private" } },
      "queries": { "info": { "model": "sample", "action": "Lims_Info" } },
      "mutations": { "enter": { "model": "sample", "action": "Push_Enter" } },
      "view": { "kind": "column", "children": [
        { "kind": "form", "id": "f", "model": "sample", "action": "Push_ResetForm", "submit": "auto",
          "key": { "lit": 1 }, "prefill": { "query": "info" } },
        { "kind": "button", "testId": "read", "label": "r", "onClick": { "refetch": "info" } },
        { "kind": "button", "testId": "enter", "label": "e", "onClick": { "run": "enter" } } ] } })");
    auto const answer = [&h](char const* note) {
        h.reply(h.dispatcher.last("Lims_Info"), std::format(R"({{"note":"{}"}})", note));
        h.settle();
    };
    answer("old");
    for (std::size_t const sent : open(h, "Push_ResetForm")) {
        h.reply(sent, "{}");
    }
    for (std::size_t const read : open(h, "Lims_Info")) {
        h.reply(read, R"({"note":"old"})");
    }
    int const input = h.byTestId("TextInput", "field_note");
    REQUIRE(h.backend.prop(input, "text") == "old");
    press(h, "read");
    press(h, "enter");
    h.backend.edit(input, "typed");
    h.settle();
    REQUIRE(open(h, "Push_ResetForm").size() == 1);
    h.reply(open(h, "Push_ResetForm").front(), "{}");
    answer("the save before");
    CHECK(h.backend.prop(input, "text") == "typed");
    std::size_t const saves = h.dispatcher.count("Push_ResetForm");
    SECTION("it takes the newest one") {
        h.reply(open(h, "Push_Enter").front(), kEntered);
        answer("newest");
        CHECK(h.backend.prop(input, "text") == "newest");
    }
    SECTION("it keeps what was saved until then") {
        h.advance(milliseconds{599});
        CHECK(h.backend.prop(input, "text") == "typed");
    }
    SECTION("it takes no older one when the newer read fails, and the next that arrives") {
        h.reply(open(h, "Push_Enter").front(), kEntered);
        h.dispatcher.fail(h.dispatcher.last("Lims_Info"));
        h.settle();
        CHECK(h.backend.prop(input, "text") == "typed");
        press(h, "read");
        answer("later");
        CHECK(h.backend.prop(input, "text") == "later");
    }
    CHECK(h.dispatcher.count("Push_ResetForm") == saves);
}

// Mutation: let each element of an exclusive `each` hold for itself alone (a read after each).
TEST_CASE("query hold: an `each` over an exclusive mutation reads once, after its last element",
          "[push][cache][hold]") {
    for (bool const lastFails : {false, true}) {
        CAPTURE(lastFails);
        Harness h{entryCatalog()};
        auto const screen = h.mount(R"({
          "vocab": "ui/1", "id": "eachEntry",
          "models": { "sample": { "type": "Lims_SampleModel", "instance": "private" } },
          "queries": { "info": { "model": "sample", "action": "Lims_Info" } },
          "mutations": { "enter": { "model": "sample", "action": "Push_Enter", "concurrency": "exclusive" } },
          "view": { "kind": "column", "children": [
            { "kind": "button", "testId": "all", "label": "a",
              "onClick": { "run": "enter", "each": { "list": [ 1, 2, 3 ] }, "as": "item",
                           "body": { "obj": { "n": { "ref": "item" } } } } },
            { "kind": "text", "text": { "fn": "format", "args": [ "{0}", { "query": "info" } ] } } ] } })");
        answerReads(h);
        press(h, "all");
        for (int element = 0; element < 3; ++element) {
            CHECK(h.dispatcher.count("Lims_Info") == 1);
            REQUIRE(open(h, "Push_Enter").size() == 1);
            if (element == 2 && lastFails) {
                h.fail(open(h, "Push_Enter").front());
            } else {
                h.reply(open(h, "Push_Enter").front(), kEntered);
            }
        }
        CHECK(h.dispatcher.count("Lims_Info") == 2);
    }
}

// Mutation: leave a run whose screen closed holding until the bound.
TEST_CASE("query hold: runs that outlive their screen end the wait for the others", "[push][cache][hold]") {
    Harness h{entryCatalog()};
    constexpr char const* kShared = R"({
      "vocab": "ui/1", "id": "shared",
      "models": { "sample": { "type": "Lims_SampleModel", "instance": 7 } },
      "queries": { "info": { "model": "sample", "action": "Lims_Info" } },
      "mutations": { "enter": { "model": "sample", "action": "Push_Enter", "concurrency": "serial" } },
      "view": { "kind": "column", "children": [
        { "kind": "button", "testId": "enter", "label": "e", "onClick": { "run": "enter" } },
        { "kind": "text", "text": { "fn": "format", "args": [ "{0}", { "query": "info" } ] } } ] } })";
    auto closing = h.mount(kShared);
    answerReads(h);
    press(h, "enter");
    press(h, "enter");
    closing.reset();
    auto const staying = h.mount(kShared);
    answerReads(h);
    std::size_t const before = h.dispatcher.count("Lims_Info");
    h.reply(open(h, "Push_Enter").front(), kEntered);
    CHECK(h.dispatcher.count("Lims_Info") == before);
    REQUIRE(open(h, "Push_Enter").size() == 1);
    h.reply(open(h, "Push_Enter").front(), kEntered);
    CHECK(h.dispatcher.count("Lims_Info") == before + 1);
}

// Mutation: start the bound anew with each run.
TEST_CASE("refetch hold: it lasts while a run holds, and no longer than its bound", "[ui][hold]") {
    morph::reactive::testing::ManualScheduler scheduler;
    ui::RefetchHold hold;
    int ranOut = 0;
    auto const start = [&](std::uint64_t run) {
        hold.hold(scheduler, milliseconds{100}, run, [&ranOut] { ++ranOut; });
    };
    CHECK_FALSE(hold.active());
    start(1);
    scheduler.advance(milliseconds{60});
    start(2);
    CHECK_FALSE(hold.release(1));
    CHECK_FALSE(hold.release(1));
    CHECK(hold.active());
    scheduler.advance(milliseconds{39});
    CHECK(ranOut == 0);
    scheduler.advance(milliseconds{1});
    CHECK(ranOut == 1);
    CHECK_FALSE(hold.active());
    start(3);
    CHECK_FALSE(hold.release(2));
    CHECK(hold.release(3));
    scheduler.advance(milliseconds{200});
    CHECK(ranOut == 1);
    start(4);
    hold.drop();
    CHECK_FALSE(hold.active());
    scheduler.advance(milliseconds{200});
    CHECK(ranOut == 1);
}
