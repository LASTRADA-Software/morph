// SPDX-License-Identifier: Apache-2.0

// What a screen's writes reach and what they leave: runs, uploads, optimistic values, watches, prefetches and the
// inputs they write.

#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <string>
#include <string_view>

#include "test_support.hpp"
#include "ui_interpreter_support.hpp"

namespace ui = morph::ui;
using ui::testing::Harness;
using ui::testing::LoggedLines;
using ui::testing::readJson;

namespace {

void press(Harness& h, std::string const& testId) {
    h.backend.click(h.byTestId("Button", testId));
    h.settle();
}

std::string ref(ui::Screen const& screen, std::string_view name) {
    return readJson(screen, R"({"ref": ")" + std::string{name} + "\"}");
}

std::string button(std::string_view testId, std::string_view commands) {
    return R"({ "kind": "button", "testId": ")" + std::string{testId} + R"(", "label": "b", "onClick": )" +
           std::string{commands} + " }";
}

// A screen of the sample model with declarations and view nodes.
std::string sample(std::string_view declarations, std::string_view view) {
    return R"({ "vocab": "ui/1", "id": "s", "models": { "sample": { "type": "Lims_SampleModel" } }, )" +
           std::string{declarations} + R"( "view": { "kind": "column", "children": [ )" + std::string{view} + " ] } }";
}

}  // namespace

// Mutation: drop the runs that wait when their screen goes, and the second note is lost without a word.
TEST_CASE("interpreter writes: a serial mutation's waiting runs are sent after the screen closed",
          "[ui][interpreter]") {
    Harness h;
    auto screen = h.mount(
        sample(R"("mutations": { "add": { "model": "sample", "action": "Lims_AddNote", "concurrency": "serial" } },)",
               button("one", R"({ "run": "add" })")));
    press(h, "one");
    press(h, "one");
    REQUIRE(h.dispatcher.count("Lims_AddNote") == 1);
    screen.reset();
    h.reply(h.dispatcher.last("Lims_AddNote"), "null");
    CHECK(h.dispatcher.count("Lims_AddNote") == 2);
}

// Mutation: read the instance when the queued run is sent, and the second run goes to the record picked meanwhile.
TEST_CASE("interpreter writes: a run goes to the instance its command started on", "[ui][interpreter]") {
    Harness h;
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "s", "state": { "id": { "init": 1 } },
      "models": { "sample": { "type": "Lims_SampleModel", "instance": { "ref": "id" } } },
      "mutations": { "add": { "model": "sample", "action": "Lims_AddNote", "concurrency": "serial" } },
      "view": { "kind": "column", "children": [ )" +
                                button("add", R"({ "run": "add" })") + "," +
                                button("move", R"({ "set": "id", "value": 2 })") + " ] } }");
    press(h, "add");
    press(h, "add");
    press(h, "move");
    REQUIRE(h.dispatcher.count("Lims_AddNote") == 1);
    h.reply(h.dispatcher.last("Lims_AddNote"), "null");
    REQUIRE(h.dispatcher.count("Lims_AddNote") == 2);
    CHECK(h.dispatcher.calls.at(h.dispatcher.last("Lims_AddNote")).instanceKey == "1");
}

// Mutation: let what a host command throws leave the mutation's settling, and its queue never sends another run.
TEST_CASE("interpreter writes: a throwing host command leaves a serial mutation running", "[ui][interpreter]") {
    LoggedLines const logged;
    Harness h;
    h.host.commands = {"boom"};
    h.host.commandThrows = "the host failed";
    auto const screen = h.mount(sample(
        R"("mutations": { "add": { "model": "sample", "action": "Lims_AddNote", "concurrency": "serial",
                                   "onSuccess": { "host": "boom" } } },)",
        button("add", R"({ "run": "add" })")));
    press(h, "add");
    press(h, "add");
    h.reply(h.dispatcher.last("Lims_AddNote"), "null");
    CHECK(h.dispatcher.count("Lims_AddNote") == 2);
    h.reply(h.dispatcher.last("Lims_AddNote"), "null");
    press(h, "add");
    CHECK(h.dispatcher.count("Lims_AddNote") == 3);
}

// Mutation: take the reply of the fetch that was in flight as current, and the row shows its old text until something
// else asks for the rows.
TEST_CASE("interpreter writes: a fetch already in flight does not undo a successful optimistic write",
          "[ui][interpreter]") {
    Harness h;
    auto const screen = h.mount(sample(
        R"("queries": { "rows": { "model": "sample", "action": "Lims_Rows" } },
           "mutations": { "rename": { "model": "sample", "action": "Lims_Rename", "body": { "obj": { "name": { "lit": "new" } } },
             "optimistic": { "query": "rows", "key": 1, "with": { "obj": { "name": { "ref": "body.name" } } } } } },)",
        R"({ "kind": "text", "testId": "name", "text": { "ref": "rows.0.name" } },)" +
            button("again", R"({ "refetch": "rows" })") + "," + button("rename", R"({ "run": "rename" })")));
    h.reply(0, R"([{"id":1,"name":"old"}])");
    press(h, "again");
    std::size_t const fetching = h.dispatcher.last("Lims_Rows");
    press(h, "rename");
    CHECK(h.text("name") == "new");
    h.reply(h.dispatcher.last("Lims_Rename"), "null");
    h.reply(fetching, R"([{"id":1,"name":"old"}])");
    // That reply may have been read before the write, so the rows are asked for once more.
    REQUIRE(h.dispatcher.count("Lims_Rows") == 3);
    h.reply(h.dispatcher.last("Lims_Rows"), R"([{"id":1,"name":"new"}])");
    CHECK(h.text("name") == "new");
}

// Mutation: load the document, and the write never does anything.
TEST_CASE("interpreter writes: an optimistic write names a query of its own scope", "[ui][document]") {
    auto const text = sample(
        R"("mutations": { "rename": { "model": "sample", "action": "Lims_Save",
             "optimistic": { "query": "head", "key": 1, "with": { "obj": { "name": "x" } } } } },)",
        R"({ "kind": "dialog", "id": "dlg", "children": [ ],
             "scope": { "queries": { "head": { "model": "sample", "action": "Lims_ListResults" } } } })");
    auto const loaded = ui::loadDocumentText(text, ui::LoadOptions{.catalog = ui::testing::corpusCatalog()});
    REQUIRE_FALSE(loaded);
    INFO(loaded.error().message());
    CHECK(loaded.error().message().contains("`head` is not a query of this scope"));
}

// Mutation: give the list a record of one field, and the other rows are gone.
TEST_CASE("interpreter writes: set reaches one member of a list's element", "[ui][interpreter]") {
    Harness h;
    auto const screen = h.mount(
        sample(R"("state": { "lines": { "init": { "lit": [ { "n": 1, "t": "a" }, { "n": 2, "t": "b" } ] } } },)",
               button("go", R"({ "set": "lines.1.n", "value": 5 })")));
    press(h, "go");
    CHECK(ref(*screen, "lines") == R"([{"n":1,"t":"a"},{"n":5,"t":"b"}])");
}

// Mutation: leave `edited` set by a write of the application's, and a cleared field counts as unsaved for ever.
TEST_CASE("interpreter writes: a value the application sets is no draft of the person's", "[ui][interpreter]") {
    Harness h;
    auto const screen =
        h.mount(sample(R"("state": { "name": { "init": "stored" } },)",
                       R"({ "kind": "textInput", "id": "in", "testId": "in", "value": { "ref": "name" } },)" +
                           button("clear", R"({ "set": "in", "value": "" })")));
    h.backend.edit(h.byTestId("TextInput", "in"), "typed");
    h.settle();
    CHECK(ref(*screen, "in.dirty") == "true");
    press(h, "clear");
    CHECK(ref(*screen, "in.dirty") == "false");
}

// Mutation: compare the draft with the value it was edited from and not with the bound one, and text typed and taken
// back stays a draft that hides the record's later values.
TEST_CASE("interpreter writes: text typed and taken back follows the record again", "[ui][interpreter]") {
    Harness h;
    auto const screen =
        h.mount(sample(R"("state": { "name": { "init": "stored" } },)",
                       R"({ "kind": "textInput", "id": "in", "testId": "in", "value": { "ref": "name" } },)" +
                           button("other", R"({ "set": "name", "value": "another" })")));
    int const input = h.byTestId("TextInput", "in");
    h.backend.edit(input, "stored!");
    h.settle();
    h.backend.edit(input, "stored");
    h.settle();
    CHECK(ref(*screen, "in.dirty") == "false");
    press(h, "other");
    CHECK(h.backend.prop(input, "text") == "another");
}

// Mutation: count a tab the person picks as the application's write, and the watch does not run.
TEST_CASE("interpreter writes: a tab the person picks is a user's write", "[ui][interpreter]") {
    Harness h;
    auto const screen = h.mount(sample(
        R"("state": { "seen": { "init": 0 } },
           "watch": [ { "on": { "ref": "t.selected" }, "source": "user", "do": { "set": "seen", "value": 1 } } ],)",
        R"({ "kind": "tabs", "id": "t", "testId": "t", "tabs": [
             { "id": "a", "label": "A", "children": [ { "kind": "text", "text": "1" } ] },
             { "id": "b", "label": "B", "children": [ { "kind": "text", "text": "2" } ] } ] })"));
    h.backend.chooseIndex(h.byTestId("Tabs", "t"), 1);
    h.settle();
    CHECK(ref(*screen, "seen") == "1");
}

// Mutation: remember the value the watch last ran for and not the one it last saw, and picking the same value after a
// save took it back runs nothing.
TEST_CASE("interpreter writes: a watch runs again for a value the application took back meanwhile",
          "[ui][interpreter]") {
    Harness h;
    auto const screen = h.mount(sample(
        R"("state": { "pick": { "init": "" }, "seen": { "init": 0 } },
           "mutations": { "add": { "model": "sample", "action": "Lims_AddNote", "onSuccess": { "set": "pick", "value": "" } } },
           "watch": [ { "on": { "ref": "pick" }, "source": "user",
             "do": { "set": "seen", "value": { "fn": "add", "args": [ { "ref": "seen" }, 1 ] } } } ],)",
        button("pick", R"({ "set": "pick", "value": "x" })") + "," + button("add", R"({ "run": "add" })")));
    press(h, "pick");
    REQUIRE(ref(*screen, "seen") == "1");
    press(h, "add");
    h.reply(h.dispatcher.last("Lims_AddNote"), "null");
    REQUIRE(ref(*screen, "pick") == R"("")");
    CHECK(ref(*screen, "seen") == "1");
    press(h, "pick");
    CHECK(ref(*screen, "seen") == "2");
}

// Mutation: read the upload's body when the file has arrived, and the file is attached to the record picked meanwhile.
TEST_CASE("interpreter writes: an upload's body is what it was when the upload started", "[ui][interpreter]") {
    Harness h;
    auto const screen = h.mount(sample(
        R"("state": { "id": { "init": 1 } },
           "mutations": { "attach": { "model": "sample", "action": "Lims_Attach", "body": { "obj": { "id": { "ref": "id" } } } } },)",
        button("up", R"({ "upload": "/tmp/a.csv", "to": "attach", "as": "ref", "id": "up" })") + "," +
            button("move", R"({ "set": "id", "value": 2 })")));
    press(h, "up");
    REQUIRE(h.host.uploadDone);
    press(h, "move");
    h.host.uploadDone(ui::Value{"file:1"});
    h.settle();
    REQUIRE(h.dispatcher.count("Lims_Attach") == 1);
    CHECK(h.dispatcher.calls.at(h.dispatcher.last("Lims_Attach")).body.contains(R"("id":1)"));
}

// Mutation: number the preview before the host took it, and the reply of the one before it is thrown away.
TEST_CASE("interpreter writes: a preview the host refuses overtakes none", "[ui][interpreter]") {
    Harness h;
    auto const screen = h.mount(sample(R"("state": { "shown": { "type": "string", "init": "" } },)",
                                       button("show", R"({ "download": "ref-1", "to": "preview", "as": "shown" })")));
    press(h, "show");
    REQUIRE(h.host.downloadDone);
    auto const first = h.host.downloadDone;
    h.host.refuseTransfers = true;
    press(h, "show");
    first(ui::Value{"local:1"});
    h.settle();
    CHECK(ref(*screen, "shown") == R"("local:1")");
}

// Mutation: forget to fetch what is shown after the host refused the sign-in, and the screen stays empty.
TEST_CASE("interpreter writes: a refused sign-in leaves the screen with its values", "[ui][interpreter]") {
    Harness h;
    h.host.refuseAll = true;
    auto const screen = h.mount(sample(
        R"("queries": { "head": { "model": "sample", "action": "Lims_Head" } },
           "mutations": { "enter": { "model": "sample", "action": "Lims_Enter", "onSuccess": { "signIn": { "from": "enter" } } } },)",
        R"({ "kind": "text", "testId": "name", "text": { "ref": "head.name" } },)" +
            button("enter", R"({ "run": "enter" })")));
    h.reply(0, R"({"name":"one"})");
    press(h, "enter");
    h.reply(h.dispatcher.last("Lims_Enter"), "{}");
    REQUIRE(h.dispatcher.count("Lims_Head") == 2);
    h.reply(h.dispatcher.last("Lims_Head"), R"({"name":"one"})");
    CHECK(h.text("name") == "one");
}

// Mutation: a run's completion not holding its channel (a channel that is still binding sends the call once bound, and
// one given up before that never does).
TEST_CASE("interpreter writes: a run holds its instance until it is answered, also past its screen",
          "[ui][interpreter]") {
    Harness h;
    auto screen = h.mount(sample(R"("mutations": { "add": { "model": "sample", "action": "Lims_AddNote" } },)",
                                 button("one", R"({ "run": "add" })")));
    press(h, "one");
    REQUIRE(h.dispatcher.count("Lims_AddNote") == 1);
    screen.reset();
    h.settle();
    CHECK(h.dispatcher.liveChannels() == 1);
    h.reply(h.dispatcher.last("Lims_AddNote"), "null");
    CHECK(h.dispatcher.liveChannels() == 0);
}

// Mutation: a reply that outlives its screen marking nothing -> the list keeps the old name.
TEST_CASE("interpreter writes: a write answered after its screen closed updates what other screens show",
          "[ui][interpreter]") {
    Harness h;
    auto const list = h.mount(sample(R"("queries": { "rows": { "model": "sample", "action": "Push_ListRows" } },)",
                                     R"({ "kind": "text", "testId": "name", "text": { "ref": "rows.0.name" } })"));
    h.reply(0, R"([{"code":"a","name":"old"}])");
    REQUIRE(h.text("name") == "old");
    auto edit = h.mount(sample(
        R"("mutations": { "save": { "model": "sample", "action": "Push_EditRow", "body": { "obj": { "code": { "lit": "a" } } } } },)",
        button("save", R"({ "run": "save" })")));
    press(h, "save");
    REQUIRE(h.dispatcher.count("Push_EditRow") == 1);
    edit.reset();
    h.settle();
    SECTION("it succeeded") {
        h.reply(h.dispatcher.last("Push_EditRow"), R"([{"code":"a","name":"new"}])");
        REQUIRE(h.dispatcher.count("Push_ListRows") == 2);
        h.reply(h.dispatcher.last("Push_ListRows"), R"([{"code":"a","name":"new"}])");
        CHECK(h.text("name") == "new");
    }
    SECTION("it failed: nothing changed, so nothing is read again") {
        h.dispatcher.fail(h.dispatcher.last("Push_EditRow"));
        h.settle();
        CHECK(h.dispatcher.count("Push_ListRows") == 1);
        CHECK(h.text("name") == "old");
    }
}

// Mutation: the channel of a read whose call throws kept with the calls in flight.
TEST_CASE("interpreter writes: a read whose call throws gives its instance up with its screen", "[ui][interpreter]") {
    Harness h;
    h.dispatcher.executeThrows = true;
    auto screen = h.mount(sample(R"("queries": { "rows": { "model": "sample", "action": "Push_ListRows" } },)",
                                 R"({ "kind": "text", "testId": "failed", "text": { "ref": "rows.$error" } })"));
    h.settle();
    CHECK(h.dispatcher.calls.empty());
    REQUIRE(h.dispatcher.liveChannels() == 1);
    screen.reset();
    h.settle();
    CHECK(h.dispatcher.liveChannels() == 0);
}
