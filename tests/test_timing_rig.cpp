// SPDX-License-Identifier: Apache-2.0

// Every command, edit and save of a screen, with its answer held while the key, the person, the rows, the page or the
// connection changes (`timing_rig.hpp`). What was asked for one record must reach that record, once, under the name
// of the person who asked, and leave the screen as if it had been answered at once.

#include <algorithm>
#include <array>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <functional>
#include <map>
#include <morph/ui/document.hpp>
#include <morph/util/datetime.hpp>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "timing_rig.hpp"

using morph::ui::CommandKind;
using morph::ui::Key;
using morph::ui::testing::Answer;
using morph::ui::testing::kMeanwhile;
using morph::ui::testing::Meanwhile;
using morph::ui::testing::nameOf;
using morph::ui::testing::Release;
using morph::ui::testing::TimedCase;
using morph::ui::testing::TimedOperation;
using morph::ui::testing::timingFaults;
using morph::ui::testing::TimingRig;

namespace {

// A mutation `save` of the record shown, whose body names it too.
std::string saving(std::string_view concurrency = "exclusive", std::string_view more = "") {
    return R"("save":{"model":"sample","action":"Rig_Save","concurrency":")" + std::string{concurrency} +
           R"(","body":{"obj":{"for":{"ref":"id"},"note":{"lit":"saved"}}})" + std::string{more} + "}";
}

std::string button(std::string_view testId, std::string_view commands) {
    return R"({"kind":"button","testId":")" + std::string{testId} + R"(","label":"b","onClick":)" +
           std::string{commands} + "}";
}

std::function<void(TimingRig&)> clicking(std::string testId, int times = 1) {
    return [testId = std::move(testId), times](TimingRig& rig) {
        for (int click = 0; click < times; ++click) {
            rig.click(testId);
        }
    };
}

// The save of what an input reports, for the record shown.
constexpr std::string_view kSaveEvent =
    R"({"run":"save","body":{"obj":{"for":{"ref":"id"},"note":{"fn":"format","args":["{0}",{"ref":"event"}]}}}})";

// An operation that is one button's command.
TimedOperation command(std::string name, std::string_view commands, std::string mutations = saving(), int times = 1) {
    return TimedOperation{.name = std::move(name),
                          .mutations = std::move(mutations),
                          .view = button("act", commands),
                          .start = clicking("act", times)};
}

// A command that follows a held save in a `seq`.
TimedOperation following(std::string name, std::string_view next, std::string_view view = "",
                         std::string_view mutations = "") {
    return TimedOperation{.name = "then " + std::move(name),
                          .mutations = saving() + std::string{mutations},
                          .view = std::string{view} + (view.empty() ? "" : ",") +
                                  button("act", R"({"seq":[{"run":"save"},)" + std::string{next} + "]}"),
                          .start = clicking("act"),
                          .continues = true};
}

constexpr std::string_view kDialog =
    R"({"kind":"dialog","id":"box","testId":"box","title":"Box","children":[
        {"kind":"textInput","id":"inside","testId":"inside","label":"Inside"}]})";

// NOLINTBEGIN(clang-analyzer-cplusplus.NewDeleteLeaks): the analyzer loses the owner of the callable that an operation's
// `std::function` heap-allocates; the operation owns it and frees it.

// The commands, by kind. A command that waits for nothing itself follows a held save.
std::vector<std::pair<CommandKind, TimedOperation>> commands() {
    std::vector<std::pair<CommandKind, TimedOperation>> out;
    auto const add = [&out](CommandKind kind, TimedOperation operation) {
        out.emplace_back(kind, std::move(operation));
    };
    using enum CommandKind;
    add(Run, command("run, exclusive", R"({"run":"save"})"));
    add(Run, command("run, serial, twice", R"({"run":"save"})", saving("serial"), 2));
    add(Run, command("run, latest, twice", R"({"run":"save"})", saving("latest"), 2));
    add(Run, command("run, parallel, twice", R"({"run":"save"})", saving("parallel"), 2));
    add(Run, command("run, each, exclusive",
                     R"({"run":"save","each":{"lit":["a","b"]},"as":"x",
                         "body":{"obj":{"for":{"ref":"id"},"note":{"ref":"x"}}}})"));
    out.back().second.continues = true;
    add(Run, command("run, optimistic", R"({"run":"save"})",
                     saving("exclusive", R"(,"optimistic":{"query":"rows","key":{"ref":"id"},
                                             "with":{"obj":{"note":{"lit":"saved"}}}})")));
    add(Run, command("run, onSuccess and onError", R"({"run":"save"})",
                     saving("exclusive", R"(,"onSuccess":{"notify":"saved"},"onError":{"notify":"not saved"})")));
    out.back().second.continues = true;
    add(Set, following("set", R"({"set":"said","value":"after"})"));
    add(Reset, following("reset", R"({"reset":"said"})"));
    add(Refetch, command("refetch", R"({"refetch":"record"})"));
    add(Refetch, command("refetch after a set of the key", R"([{"set":"id","value":3},{"refetch":"record"}])"));
    add(Refetch, following("refetch", R"({"refetch":"record"})"));
    add(Open, following("open", R"({"open":"box"})", kDialog));
    add(Close, following("close", R"({"close":"self"})"));
    add(Navigate, command("navigate", R"({"navigate":"picker","as":"dialog","params":{"obj":{"for":{"ref":"id"}}},
                                          "onResult":{"set":"said","value":{"ref":"event"}},
                                          "onCancel":{"set":"said","value":"cancelled"}})"));
    add(Return, following("return", R"({"return":"done"})"));
    add(Focus, following("focus", R"({"focus":"field"})", R"({"kind":"textInput","id":"field","label":"Field"})"));
    add(Host, following("host", R"({"host":"ping","args":"x"})"));
    add(Navigate, command("navigate, then run", R"({"navigate":"picker","as":"dialog",
                                                    "onResult":{"run":"save"},"onCancel":{"run":"save"}})"));
    out.back().second.continues = true;
    add(SwitchBackend, command("switchBackend, then run", R"({"seq":[{"switchBackend":"other"},{"run":"save"}]})"));
    out.back().second.continues = true;
    add(SwitchBackend, command("switchBackend", R"({"seq":[{"switchBackend":"other"},{"notify":"switched"}]})"));
    out.back().second.continues = true;
    add(ResetPrefs, following("resetPrefs", R"({"resetPrefs":"all"})"));
    add(SetLocale, following("setLocale", R"({"setLocale":"de"})"));
    add(SetContext, following("setContext", R"({"setContext":"lab-2"})"));
    add(Notify, following("notify", R"({"notify":"saved","role":"success"})"));
    add(Seq, following("run", R"({"run":"sign"})", "",
                       R"(,"sign":{"model":"sample","action":"Rig_Sign","body":{"obj":{"for":{"ref":"id"}}}})"));
    add(All,
        command("all", R"({"seq":[{"all":[{"run":"save"},{"run":"sign"}]},{"notify":"both"}]})",
                saving() + R"(,"sign":{"model":"sample","action":"Rig_Sign","body":{"obj":{"for":{"ref":"id"}}}})"));
    out.back().second.continues = true;
    add(If, following("if", R"({"if":[true,{"notify":"yes"},{"notify":"no"}]})"));
    add(CancelClose,
        TimedOperation{.name = "then cancelClose",
                       .members = R"("onClose":{"seq":[{"run":"save"},{"cancelClose":true},{"notify":"kept open"}]},)",
                       .mutations = saving(),
                       .view = button("act", R"({"set":"said","value":"x"})"),
                       .start = [](TimingRig& rig) { rig.requestClose(); },
                       .continues = true});
    add(Retry,
        TimedOperation{.name = "then retry",
                       .queries = R"(,"broken":{"model":"lab","action":"Rig_Broken"})",
                       .mutations = saving(),
                       .view = R"({"kind":"boundary","children":[{"kind":"text","text":{"ref":"broken"}}],"error":[)" +
                               button("act", R"({"seq":[{"run":"save"},{"retry":true},{"notify":"tried"}]})") + "]}",
                       .start = clicking("act"),
                       .continues = true});
    add(SignIn, command("signIn", R"({"run":"login"})",
                        R"("login":{"model":"lab","action":"Rig_Login","body":{"obj":{"note":{"lit":"in"}}},
                                    "onSuccess":{"signIn":{"from":"login"}}})"));
    out.back().second.continues = true;
    add(SignOut, following("signOut", R"({"signOut":true})"));
    add(Upload, command("upload", R"({"upload":"/a.csv","to":"save","as":"note","id":"up"})"));
    out.back().second.continues = true;
    add(Upload,
        command("upload into bytes", R"({"upload":"/a.csv","to":"save","as":"note","id":"up","into":"bytes"})"));
    out.back().second.continues = true;
    add(Download,
        command("download and save", R"({"seq":[{"download":"file:7","save":"dialog"},{"notify":"kept"}]})"));
    out.back().second.continues = true;
    add(Download, command("download, then run", R"({"seq":[{"download":"file:7","save":"dialog"},{"run":"save"}]})"));
    out.back().second.continues = true;
    add(Download, command("download to a preview", R"({"download":"file:7","to":"preview","as":"said"})"));
    add(Download, command("download from bytes",
                          R"({"seq":[{"download":"YWJj","from":"bytes","save":"dialog","name":"a.txt",
                                      "type":"text/plain"},{"notify":"kept"}]})"));
    out.back().second.continues = true;
    return out;
}

// NOLINTEND(clang-analyzer-cplusplus.NewDeleteLeaks)

// Whether @p operation is a command that waits behind a held save.
bool followsSave(TimedOperation const& operation) { return operation.name.starts_with("then "); }

// The commands' operations that @p wanted accepts.
std::vector<TimedOperation> commandsWhere(std::function<bool(TimedOperation const&)> const& wanted) {
    std::vector<TimedOperation> out;
    for (auto& [kind, operation] : commands()) {
        if (wanted(operation)) {
            out.push_back(std::move(operation));
        }
    }
    return out;
}

// An input whose event saves the record shown.
TimedOperation input(std::string name, std::string node, std::function<void(TimingRig&)> start) {
    return TimedOperation{
        .name = std::move(name), .mutations = saving("serial"), .view = std::move(node), .start = std::move(start)};
}

std::string field(std::string_view kind, std::string_view event, std::string_view more = "") {
    return R"({"kind":")" + std::string{kind} + R"(","testId":"f","label":"F",)" + std::string{more} + "\"" +
           std::string{event} + "\":" + std::string{kSaveEvent} + "}";
}

std::string form(std::string_view submit) {
    return R"({"kind":"form","id":"form","testId":"form","model":"sample","action":"Rig_Form","submit":")" +
           std::string{submit} + R"(","key":{"ref":"id"},"prefill":{"ref":"record"},"onSuccess":{"notify":"kept"}})";
}

constexpr std::string_view kItems = R"({"kind":"collection","testId":"items","model":"sample","action":"Rig_Items"})";

std::string table(std::string_view more = "") {
    return R"({"kind":"table","id":"t","testId":"t","model":"sample","table":"samples")" + std::string{more} + "}";
}

// The inputs whose events run a command of the document.
std::vector<TimedOperation> inputs() {
    std::vector<TimedOperation> out;
    out.push_back(input("text input", field("textInput", "onCommit"), [](TimingRig& rig) { rig.type("f", "typed"); }));
    out.push_back(input("text input, twice", field("textInput", "onCommit"), [](TimingRig& rig) {
        rig.type("f", "typed");
        rig.type("f", "typed again");
    }));
    out.push_back(input("text input over the record",
                        field("textInput", "onCommit", R"("value":{"ref":"record.note"},)"),
                        [](TimingRig& rig) { rig.type("f", "typed"); }));
    out.push_back(input("checkbox", field("checkbox", "onToggle"),
                        [](TimingRig& rig) { rig.backend().toggle(rig.widget("Checkbox", "f")); }));
    out.push_back(input("select", field("select", "onChoose", R"("options":{"lit":["a","b"]},)"), [](TimingRig& rig) {
        rig.backend().choose(rig.widget("Select", "f"), Key{std::string{"b"}});
    }));
    out.push_back(input("date input", field("dateTimeInput", "onCommit", R"("mode":"date",)"), [](TimingRig& rig) {
        rig.backend().setDateTime(rig.widget("DateTimeInput", "f"),
                                  morph::time::Timestamp{morph::time::DateTime::fromIso8601("2026-03-04T00:00:00Z")});
    }));
    out.push_back(input("slider", field("slider", "onCommit", R"("min":0,"max":9,)"),
                        [](TimingRig& rig) { rig.backend().slide(rig.widget("Slider", "f"), 4); }));
    out.push_back(input("colour input", field("colorInput", "onCommit"), [](TimingRig& rig) {
        static_cast<void>(rig.backend().typeColor(rig.widget("ColorInput", "f"), "#102030"));
    }));
    return out;
}

// The edits and saves that a form, a collection, a wizard or a list makes.
std::vector<TimedOperation> formsAndRows() {
    std::vector<TimedOperation> out;
    out.push_back({.name = "automatic form",
                   .view = form("auto"),
                   .start = [](TimingRig& rig) { rig.type("field_name", "typed"); },
                   .continues = true});
    out.push_back({.name = "automatic form, an edit behind the save",
                   .view = form("auto"),
                   .start =
                       [](TimingRig& rig) {
                           rig.type("field_name", "typed");
                           rig.type("field_note", "and more");
                       },
                   .continues = true});
    out.push_back({.name = "form with a button",
                   .view = form("explicit"),
                   .start =
                       [](TimingRig& rig) {
                           rig.type("field_name", "typed");
                           rig.click("form_submit");
                       },
                   .continues = true});
    out.push_back({.name = "row editor of a collection", .view = std::string{kItems}, .start = [](TimingRig& rig) {
                       rig.click("rowOpen_12");
                       rig.type("field_name", "typed");
                   }});
    out.push_back({.name = "row action of a collection", .view = std::string{kItems}, .start = [](TimingRig& rig) {
                       rig.click("rowAction_Rig_Drop_12");
                       rig.click("confirm_accept");
                   }});
    out.push_back(
        {.name = "wizard step",
         .view = R"({"kind":"wizard","testId":"flow","model":"sample","action":"Lims_CaptureConcentration"})",
         .start = [](TimingRig& rig) {
             rig.type("field_sampleId", "7");
             rig.type("field_concentration", "1");
         }});
    out.push_back({.name = "button in a list's row",
                   .mutations = saving(),
                   .view = R"({"kind":"forEach","rows":{"ref":"rows"},"key":{"row":"id"},"children":[
                       {"kind":"button","testId":"row","label":"r",
                        "onClick":{"run":"save","body":{"obj":{"note":{"row":"name"}}}}}]})",
                   .start = clicking("row")});
    return out;
}

// The edits of single table cells.
std::vector<TimedOperation> tableCells() {
    std::vector<TimedOperation> out;
    out.push_back(
        {.name = "table cell", .view = table(), .start = [](TimingRig& rig) { rig.typeCell(1, "count", "5"); }});
    out.push_back({.name = "table cell, twice", .view = table(), .start = [](TimingRig& rig) {
                       rig.typeCell(1, "count", "5");
                       rig.typeCell(1, "count", "6");
                   }});
    out.push_back({.name = "table cells of two rows", .view = table(), .start = [](TimingRig& rig) {
                       rig.typeCell(0, "label", "typed");
                       rig.typeCell(2, "remark", "typed");
                   }});
    return out;
}

// The edit of a whole table row, and a command over a table's selection.
std::vector<TimedOperation> tableRows() {
    std::vector<TimedOperation> out;
    out.push_back({.name = "table row", .view = table(R"(,"editMode":"row")"), .start = [](TimingRig& rig) {
                       rig.typeCell(1, "count", "5");
                       rig.typeCell(1, "label", "typed");
                       rig.typeCell(2, "label", "next");
                   }});
    out.push_back({.name = "run over a table's selection",
                   .mutations = R"("tag":{"model":"sample","action":"Lims_TagRows",
                                          "body":{"obj":{"rows":{"ref":"t.selectionSet"}}}})",
                   .view = table(R"(,"selectionMode":"multiple")") + "," + button("act", R"({"run":"tag"})"),
                   .start = [](TimingRig& rig) {
                       rig.backend().selectRows(rig.widget("Table", "t"),
                                                {Key{std::int64_t{1}}, Key{std::int64_t{3}}});
                       rig.settle();
                       rig.click("act");
                   }});
    return out;
}

// A difference the timing is meant to make, or a defect that is not repaired yet: an operation and a change.
struct Known {
    std::string_view operation;
    Meanwhile change;
    std::string_view why;
};

constexpr std::string_view kStepReads =
    "a command that waits for an answer starts after it, and its body and instance are those of its own start";
constexpr std::string_view kDraftStays =
    "a draft is kept until the bound value equals it, and another record's does not";
constexpr std::string_view kRefusalLeavesRow =
    "a refusal moves the focus of a table still shown back to its row, which commits the row being typed in; the "
    "draft "
    "of a table that was left goes";

constexpr std::array kKnown{
    Known{.operation = "then run", .change = Meanwhile::OtherRecord, .why = kStepReads},
    Known{.operation = "navigate, then run", .change = Meanwhile::OtherRecord, .why = kStepReads},
    Known{.operation = "switchBackend, then run", .change = Meanwhile::OtherRecord, .why = kStepReads},
    Known{.operation = "download, then run", .change = Meanwhile::OtherRecord, .why = kStepReads},
    Known{.operation = "text input over the record", .change = Meanwhile::OtherRecord, .why = kDraftStays},
    Known{.operation = "table row", .change = Meanwhile::OtherRecord, .why = kRefusalLeavesRow},
    Known{.operation = "table row", .change = Meanwhile::ThereAndBack, .why = kRefusalLeavesRow},
    Known{.operation = "table row", .change = Meanwhile::PageClosed, .why = kRefusalLeavesRow},
    Known{.operation = "table row", .change = Meanwhile::PageReopened, .why = kRefusalLeavesRow},
};

// The name a failure and `kKnown` go by.
std::string caseName(std::string_view operation, Meanwhile change) {
    return std::string{operation} + " | " + std::string{nameOf(change)};
}

// Runs every case of @p operations and gathers what the timing changed, by operation and change.
std::map<std::string, std::string> faultsOf(std::vector<TimedOperation> const& operations) {
    std::map<std::string, std::string> out;
    for (TimedOperation const& operation : operations) {
        for (Meanwhile const change : kMeanwhile) {
            std::string const name = caseName(operation.name, change);
            for (Answer const answer : {Answer::Done, Answer::Refused, Answer::Lost}) {
                // What was held on a connection that is gone ends with it.
                if (change == Meanwhile::Reconnected && answer != Answer::Lost) {
                    continue;
                }
                for (Release const release : {Release::OldestFirst, Release::NewestFirst}) {
                    std::string const faults =
                        timingFaults(operation, TimedCase{.change = change, .answer = answer, .release = release});
                    if (!faults.empty()) {
                        out[name] += std::string{nameOf(answer)} +
                                     (release == Release::NewestFirst ? ", newest first:\n" : ":\n") + faults;
                    }
                }
            }
        }
    }
    return out;
}

// Fails for every difference `kKnown` does not list, and for every one it lists that is gone.
void checkAll(std::vector<TimedOperation> const& operations) {
    std::map<std::string, std::string> const found = faultsOf(operations);
    std::set<std::string> known;
    for (Known const& one : kKnown) {
        if (std::ranges::contains(operations, one.operation, &TimedOperation::name)) {
            known.insert(caseName(one.operation, one.change));
        }
    }
    for (auto const& [name, faults] : found) {
        INFO(name << "\n" << faults);
        CHECK(known.contains(name));
    }
    for (std::string const& name : known) {
        INFO(name << " no longer differs: take it out of kKnown");
        CHECK(found.contains(name));
    }
}

// Every command of `ui/1`: a new one fails to compile here, and its case below until it has an operation. Nothing for
// a value past the last.
std::string_view nameOfCommand(CommandKind kind) {
    switch (kind) {
        case CommandKind::Set:
            return "set";
        case CommandKind::Reset:
            return "reset";
        case CommandKind::Run:
            return "run";
        case CommandKind::Refetch:
            return "refetch";
        case CommandKind::Open:
            return "open";
        case CommandKind::Close:
            return "close";
        case CommandKind::Navigate:
            return "navigate";
        case CommandKind::Return:
            return "return";
        case CommandKind::Focus:
            return "focus";
        case CommandKind::Host:
            return "host";
        case CommandKind::SwitchBackend:
            return "switchBackend";
        case CommandKind::ResetPrefs:
            return "resetPrefs";
        case CommandKind::SetLocale:
            return "setLocale";
        case CommandKind::SetContext:
            return "setContext";
        case CommandKind::Notify:
            return "notify";
        case CommandKind::Seq:
            return "seq";
        case CommandKind::All:
            return "all";
        case CommandKind::If:
            return "if";
        case CommandKind::CancelClose:
            return "cancelClose";
        case CommandKind::Retry:
            return "retry";
        case CommandKind::SignIn:
            return "signIn";
        case CommandKind::SignOut:
            return "signOut";
        case CommandKind::Upload:
            return "upload";
        case CommandKind::Download:
            return "download";
        default:
            return "";
    }
}

}  // namespace

// The operations are spread over several cases, because each case runs under the time limit of one test, and a
// sanitizer build on a busy runner takes minutes over all of them.

TEST_CASE("timing rig: every command has an operation", "[ui][interpreter][timing]") {
    std::set<CommandKind> covered;
    for (auto const& [kind, operation] : commands()) {
        covered.insert(kind);
    }
    for (int value = 0; !nameOfCommand(static_cast<CommandKind>(value)).empty(); ++value) {
        INFO(nameOfCommand(static_cast<CommandKind>(value)) << " has no operation in commands()");
        CHECK(covered.contains(static_cast<CommandKind>(value)));
    }
}

// The two cases below fail when what the person before started is sent after a sign-in: without the `left` check in
// `MutationRuntime::next`, `run` or `settle`, or the one on a download's, a switch's or a navigation's answer.
TEST_CASE("timing rig: commands that start by themselves", "[ui][interpreter][timing]") {
    checkAll(commandsWhere([](TimedOperation const& operation) { return !followsSave(operation); }));
}
TEST_CASE("timing rig: commands that follow a held save", "[ui][interpreter][timing]") {
    checkAll(commandsWhere(followsSave));
}

// The four cases below fail when a waiting edit goes to the record shown by then, or out under the next person's
// name: without `FormSessionOptions::target`, the check in `ScreenCore::aliasTarget`, or `TableRuns::cleared`.
TEST_CASE("timing rig: inputs", "[ui][interpreter][forms][timing]") { checkAll(inputs()); }
TEST_CASE("timing rig: forms and rows", "[ui][interpreter][forms][timing]") { checkAll(formsAndRows()); }
TEST_CASE("timing rig: table cells", "[ui][interpreter][table][timing]") { checkAll(tableCells()); }
TEST_CASE("timing rig: table rows and selection", "[ui][interpreter][table][timing]") { checkAll(tableRows()); }
