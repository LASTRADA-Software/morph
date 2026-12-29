// SPDX-License-Identifier: Apache-2.0
//
// `jobsList` (ui/author_jobs.hpp), mounted on the recording backend and driven, and the framework's own messages
// (ui/framework_messages.hpp). Specified in docs/spec/core/jobs.md, "On screen and accessibility".

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <morph/core/action_refusal.hpp>
#include <morph/core/changes.hpp>
#include <morph/core/confirmation.hpp>
#include <morph/core/wire.hpp>
#include <morph/jobs/jobs.hpp>
#include <morph/ui/author.hpp>
#include <morph/ui/author_jobs.hpp>
#include <morph/ui/framework_messages.hpp>
#include <morph/ui/interpreter.hpp>
#include <morph/ui/message.hpp>
#include <morph/ui/shell_parts_model.hpp>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui_interpreter_support.hpp"
#include "ui_jobs_list_support.hpp"

namespace {

namespace author = morph::ui::author;
namespace jobs = morph::jobs;
namespace ui = morph::ui;
using ui::testing::exportJob;
using ui::testing::jobsReply;

/// A mounted jobs list, read by `ana`.
struct ListRig {
    explicit ListRig(author::JobsListOptions const& options = {}, std::string const& locale = "en")
        : screens{ui::testing::jobsScreens(options)}, h{screens.catalog()} {
        h.session.setLocale(locale);
        h.session.setSessionValues({{"principal", ui::Value{std::string{"ana"}}}});
        screen = h.mount(screens.find("jobs")->text);
    }

    /// Answers the list's latest query.
    void show(std::vector<jobs::JobView> listed, std::optional<jobs::JobPosition> next = std::nullopt) {
        h.reply(h.dispatcher.last("Morph_ListJobs"), jobsReply(std::move(listed), std::move(next)));
    }

    /// Tells the session that jobs changed, as the server's event does, and answers the query that follows.
    void refresh(std::vector<jobs::JobView> listed) {
        auto const asked = h.dispatcher.count("Morph_ListJobs");
        morph::wire::ChangesBody changes;
        changes.records.push_back(morph::effects::RecordChange{.record = "Morph_Job", .keys = std::nullopt});
        h.session.applyChanges(changes);
        h.settle();
        REQUIRE(h.dispatcher.count("Morph_ListJobs") == asked + 1);
        show(std::move(listed));
    }

    /// The buttons a person can press, by their labels, in the order they are drawn.
    [[nodiscard]] std::vector<std::string> buttons() const {
        std::vector<std::string> labels;
        for (int const button : h.backend.all("Button")) {
            if (h.backend.prop(button, "tooltip").empty() || h.backend.prop(button, "visible") == "false") {
                continue;
            }
            labels.push_back(h.backend.prop(button, "label"));
        }
        return labels;
    }

    [[nodiscard]] bool shows(std::string_view kind, std::string const& text) const {
        return h.backend.find(kind, "text", text).has_value();
    }

    void press(std::string_view tooltip) {
        h.backend.click(h.find("Button", "tooltip", tooltip));
        h.settle();
    }

    /// What was announced, oldest first.
    [[nodiscard]] std::vector<std::string> announced() const {
        std::vector<std::string> lines;
        std::ranges::copy_if(h.host.log, std::back_inserter(lines),
                             [](std::string const& line) { return line.starts_with("notify"); });
        return lines;
    }

    author::ScreenRegistry screens;
    ui::testing::Harness h;
    std::unique_ptr<ui::Screen> screen;
};

using Lines = std::vector<std::string>;

jobs::JobView job(std::string id, std::string state, std::string action) {
    auto made = exportJob(std::move(id), std::move(state));
    made.action = std::move(action);
    return made;
}

}  // namespace

// Mutations: offer retry for any ended job; offer cancel for an ended one; offer pause without `operated`; leave the
// file's `ref` out of the download's condition.
TEST_CASE("jobs list: a row has the buttons its job's state allows, and no other", "[ui][author][jobs]") {
    struct Row {
        std::string state;
        std::string requested;
        bool operated;
        Lines buttons;
    };
    auto const row =
        GENERATE(Row{.state = "queued", .requested = "", .operated = false, .buttons = {"Cancel"}},
                 Row{.state = "running", .requested = "", .operated = false, .buttons = {"Cancel"}},
                 Row{.state = "paused", .requested = "", .operated = false, .buttons = {"Cancel"}},
                 Row{.state = "succeeded", .requested = "", .operated = false, .buttons = {"Dismiss"}},
                 Row{.state = "failed", .requested = "", .operated = false, .buttons = {"Dismiss", "Retry"}},
                 Row{.state = "cancelled", .requested = "", .operated = false, .buttons = {"Dismiss"}},
                 Row{.state = "queued", .requested = "", .operated = true, .buttons = {"Cancel", "Pause"}},
                 Row{.state = "running", .requested = "", .operated = true, .buttons = {"Cancel", "Pause"}},
                 Row{.state = "running", .requested = "pause", .operated = true, .buttons = {"Cancel", "Resume"}},
                 Row{.state = "paused", .requested = "", .operated = true, .buttons = {"Cancel", "Resume"}},
                 Row{.state = "succeeded", .requested = "", .operated = true, .buttons = {"Dismiss"}},
                 Row{.state = "failed", .requested = "", .operated = true, .buttons = {"Dismiss", "Retry"}});
    INFO(row.state << " requested=" << row.requested << " operated=" << row.operated);
    ListRig rig;
    auto shown = exportJob("a", row.state);
    shown.requested = row.requested;
    shown.operated = row.operated;
    rig.show({shown});
    auto buttons = rig.buttons();
    std::ranges::sort(buttons);
    CHECK(buttons == row.buttons);
}

TEST_CASE("jobs list: a file is downloaded by its reference and name, when the reader has a reference",
          "[ui][author][jobs]") {
    ListRig rig;
    auto mine = job("a", "succeeded", "ExportMine");
    mine.file = jobs::JobFile{.ref = "ref-1", .name = "orders.csv", .type = "text/csv", .size = 3};
    auto theirs = job("b", "succeeded", "ExportTheirs");
    theirs.file = jobs::JobFile{.ref = "", .name = "secret.csv", .type = "text/csv", .size = 3};
    rig.show({mine, theirs});
    CHECK_FALSE(rig.h.backend.find("Button", "tooltip", "Download secret.csv"));
    rig.press("Download orders.csv");
    CHECK(rig.h.host.log == Lines{R"(download "ref-1" dialog "orders.csv")"});
}

// Mutation: send another verb's action, or another row's id.
TEST_CASE("jobs list: each button sends its action for its row, and the list is asked again", "[ui][author][jobs]") {
    struct Press {
        std::string tooltip;
        std::string action;
        std::string id;
    };
    auto const press = GENERATE(Press{.tooltip = "Cancel Queued", .action = "Morph_CancelJob", .id = "q"},
                                Press{.tooltip = "Pause Queued", .action = "Morph_PauseJob", .id = "q"},
                                Press{.tooltip = "Resume Paused", .action = "Morph_ResumeJob", .id = "p"},
                                Press{.tooltip = "Retry Failed", .action = "Morph_RetryJob", .id = "f"},
                                Press{.tooltip = "Dismiss Failed", .action = "Morph_DismissJob", .id = "f"});
    INFO(press.tooltip);
    ListRig rig;
    auto queued = job("q", "queued", "Queued");
    auto paused = job("p", "paused", "Paused");
    queued.operated = true;
    paused.operated = true;
    rig.show({queued, paused, job("f", "failed", "Failed")});
    auto const asked = rig.h.dispatcher.count("Morph_ListJobs");
    rig.press(press.tooltip);
    REQUIRE(rig.h.dispatcher.count(press.action) == 1);
    CHECK(rig.h.dispatcher.calls.at(rig.h.dispatcher.last(press.action)).body == R"({"id":")" + press.id + R"("})");
    rig.h.reply(rig.h.dispatcher.last(press.action), "{}");
    CHECK(rig.h.dispatcher.count("Morph_ListJobs") == asked + 1);
}

TEST_CASE("jobs list: a refused button says why, in the catalogue's words", "[ui][author][jobs]") {
    ListRig rig;
    rig.show({job("q", "queued", "Queued")});
    rig.press("Cancel Queued");
    rig.h.failWith(
        rig.h.dispatcher.last("Morph_CancelJob"),
        std::make_exception_ptr(morph::model::ActionRefusal{"morph.jobs.finished", {}, "the job j-17 has ended"}));
    CHECK(rig.announced() == Lines{"notify error This job has already ended."});
}

// Mutations: show the server's `message` for an error without a code; drop the `requested` badge; show a job's
// progress text when it is not running.
TEST_CASE("jobs list: a row says its state, what waits, its progress and why it failed", "[ui][author][jobs]") {
    ListRig rig;
    auto running = job("r", "running", "Run");
    running.progress = {.done = 3, .total = 4, .code = "orders.reading"};
    running.requested = "cancel";
    auto unknown = job("u", "running", "Unmeasured");
    auto coded = job("c", "failed", "Coded");
    coded.error = jobs::JobError{.code = "morph.jobs.timeout", .args = {}, .message = "step 4 of j-9 ran 31 s"};
    auto uncoded = job("t", "failed", "Uncoded");
    uncoded.error = jobs::JobError{.code = "", .args = {}, .message = "SQLSTATE 40001"};
    auto waiting = job("w", "queued", "Waiting");
    waiting.retryAt = {morph::time::DateTime{}};
    rig.show({running, unknown, coded, uncoded, waiting});

    CHECK(rig.shows("Badge", "Running"));
    CHECK(rig.shows("Badge", "Cancelling"));
    CHECK(rig.h.backend.prop(rig.h.find("Button", "tooltip", "Cancel Run"), "enabled") == "false");
    CHECK(rig.h.backend.prop(rig.h.find("Progress", "label", "orders.reading"), "value") == "0.75");
    CHECK(rig.h.backend.prop(rig.h.find("Progress", "label", "Unmeasured"), "value") == "none");
    CHECK(rig.h.backend.all("Progress").size() == 2);
    CHECK(rig.shows("Badge", "Failed"));
    CHECK(rig.shows("Text", "The job took too long."));
    CHECK(rig.shows("Text", "This could not be completed."));
    CHECK(rig.shows("Badge", "Waiting"));
    CHECK(rig.shows("Text", "Tried again at 1970-01-01 00:00"));
    CHECK_FALSE(rig.h.backend.dump().contains("SQLSTATE"));
    CHECK_FALSE(rig.h.backend.dump().contains("j-9"));
}

// A list that reads a text it does not show reports a key nobody can add to a catalogue.
TEST_CASE("jobs list: with its jobs named, it asks the catalogue for no message that is not there",
          "[ui][author][jobs]") {
    ListRig rig;
    rig.h.session.setTranslations([](std::string_view key, std::string_view) -> std::optional<std::string> {
        return key == "jobs.ExportOrders" ? std::optional<std::string>{"Orders export"} : std::nullopt;
    });
    rig.h.settle();
    rig.show({exportJob("a", "running"), exportJob("b", "queued"), exportJob("c", "succeeded"),
              exportJob("d", "cancelled")});
    CHECK(rig.shows("Text", "Orders export"));
    CHECK(rig.h.backend.find("Button", "tooltip", "Dismiss Orders export"));
    std::string reported;
    for (auto const& line : rig.h.diagnostics) {
        reported += line.message() + "\n";
    }
    CHECK(reported.empty());
}

TEST_CASE("jobs list: it is German for a German reader, table name and buttons included", "[ui][author][jobs]") {
    ListRig const rig{{}, "de"};
    CHECK(rig.h.backend.find("Table", "a11yName", "Aufträge"));
    CHECK(rig.h.backend.find("EmptyState", "title", "Keine Aufträge"));
}

// Mutations: do not remember what was unfinished (every ended job is announced on arrival); do not compare the
// principal (another's job is announced); announce progress.
TEST_CASE("jobs list: a job of the person's own that ends is announced once, politely", "[ui][author][jobs]") {
    ListRig rig;
    auto other = job("o", "running", "Other");
    other.principal = "ben";
    rig.show({job("a", "running", "Export"), other, job("old", "succeeded", "Old")});
    CHECK(rig.announced().empty());

    auto moved = job("a", "running", "Export");
    moved.progress = {.done = 1, .total = 2};
    rig.refresh({moved, other, job("old", "succeeded", "Old")});
    CHECK(rig.announced().empty());

    other.state = "succeeded";
    rig.refresh({job("a", "succeeded", "Export"), other, job("old", "succeeded", "Old")});
    CHECK(rig.announced() == Lines{"notify  Export: Done"});
    CHECK(rig.h.backend.focused() == 0);

    rig.refresh({job("a", "succeeded", "Export"), other});
    CHECK(rig.announced().size() == 1);
}

TEST_CASE("jobs list: several jobs that end together are announced as a number", "[ui][author][jobs]") {
    ListRig rig;
    rig.show({job("a", "running", "A"), job("b", "queued", "B")});
    rig.refresh({job("a", "succeeded", "A"), job("b", "cancelled", "B")});
    CHECK(rig.announced() == Lines{"notify  2 jobs have ended"});
}

// Mutations: take the row after the last (nothing is focused); take the row before in every case.
TEST_CASE("jobs list: dismissing moves the focus to the next row, or to the one before the last",
          "[ui][author][jobs]") {
    ListRig rig;
    auto const first = job("a", "succeeded", "A");
    auto const second = job("b", "running", "B");
    auto const third = job("c", "failed", "C");
    auto const focusedTooltip = [&rig] {
        int const focused = rig.h.backend.focused();
        return focused == 0 ? std::string{} : rig.h.backend.prop(focused, "tooltip");
    };
    rig.show({first, second, third});
    REQUIRE(focusedTooltip().empty());
    SECTION("the next") {
        rig.press("Dismiss A");
        rig.h.reply(rig.h.dispatcher.last("Morph_DismissJob"), "{}");
        CHECK(focusedTooltip() == "Cancel B");
        rig.show({second, third});
    }
    SECTION("the one before the last") {
        rig.press("Dismiss C");
        rig.h.reply(rig.h.dispatcher.last("Morph_DismissJob"), "{}");
        CHECK(focusedTooltip() == "Cancel B");
        rig.show({first, second});
    }
    CHECK(focusedTooltip() == "Cancel B");
}

TEST_CASE("jobs list: dismissing the only job leaves the empty list", "[ui][author][jobs]") {
    ListRig rig;
    rig.show({job("a", "succeeded", "A")});
    rig.press("Dismiss A");
    rig.h.reply(rig.h.dispatcher.last("Morph_DismissJob"), "{}");
    rig.show({});
    CHECK(rig.h.backend.find("EmptyState", "title", "No jobs"));
}

// Mutation: ask for the next page from the last row shown in place of the reply's `next`.
TEST_CASE("jobs list: older jobs are a page away, and the newest one press back", "[ui][author][jobs]") {
    ListRig rig{{.pageSize = 1}};
    auto const firstBody = rig.h.dispatcher.calls.at(rig.h.dispatcher.last("Morph_ListJobs")).body;
    CHECK(firstBody.contains(R"("limit":1)"));
    CHECK_FALSE(firstBody.contains("cursor-id"));
    rig.show({job("a", "succeeded", "A")}, jobs::JobPosition{.createdAt = {}, .id = "cursor-id"});
    rig.h.backend.click(rig.h.find("Button", "label", "Older"));
    rig.h.settle();
    CHECK(rig.h.dispatcher.calls.at(rig.h.dispatcher.last("Morph_ListJobs")).body.contains(R"("id":"cursor-id")"));
    rig.show({job("b", "succeeded", "B")});
    CHECK(rig.h.backend.find("Button", "tooltip", "Dismiss B"));
    CHECK(rig.h.backend.prop(rig.h.find("Button", "label", "Older"), "visible") == "false");
    rig.h.backend.click(rig.h.find("Button", "label", "Newest"));
    rig.h.settle();
    CHECK(rig.h.backend.find("Button", "tooltip", "Dismiss A"));
}

TEST_CASE("jobs list: an operator's list asks for everyone's jobs and names their person", "[ui][author][jobs]") {
    ListRig own;
    CHECK(own.h.dispatcher.calls.at(own.h.dispatcher.last("Morph_ListJobs")).body.contains(R"("all":false)"));
    own.show({exportJob("a", "running")});
    CHECK_FALSE(own.shows("Text", "ana"));

    ListRig everyones{{.everyones = true}};
    CHECK(
        everyones.h.dispatcher.calls.at(everyones.h.dispatcher.last("Morph_ListJobs")).body.contains(R"("all":true)"));
    everyones.show({exportJob("a", "running")});
    CHECK(everyones.shows("Text", "ana"));
}

TEST_CASE("jobs list: a refused list says why", "[ui][author][jobs]") {
    ListRig rig{{.everyones = true}};
    rig.h.failWith(rig.h.dispatcher.last("Morph_ListJobs"), std::make_exception_ptr(morph::model::ActionRefusal{
                                                                "morph.jobs.operatorOnly", {}, "not an operator"}));
    CHECK(rig.shows("Text", "Only an operator may do this."));
}

TEST_CASE("jobs list: a page holds 1 to 100 jobs", "[ui][author][jobs]") {
    auto const added = [](std::int32_t pageSize) {
        author::ScreenRegistry screens;
        return screens
            .add(author::screen("jobs",
                                [pageSize](author::Scope& screen) {
                                    return author::column({author::jobsList(screen, {.pageSize = pageSize})});
                                }))
            .has_value();
    };
    CHECK(added(1));
    CHECK(added(jobs::kMaxListed));
    CHECK_FALSE(added(0));
    CHECK_FALSE(added(jobs::kMaxListed + 1));
}

TEST_CASE("jobs list: two lists with two names fit one screen", "[ui][author][jobs]") {
    author::ScreenRegistry screens;
    auto const added = screens.add(author::screen("both", [](author::Scope& screen) {
        return author::column({author::jobsList(screen, {.name = "mine"}),
                               author::jobsList(screen, {.name = "all", .everyones = true})});
    }));
    INFO((added ? std::string{} : added.error().message()));
    CHECK(added.has_value());
}

namespace {

/// Every string literal under the jobs' sources that is a `morph.jobs.*` code.
std::set<std::string> codesInSources() {
    std::set<std::string> codes;
    // Spelled out and not a std::regex: libstdc++'s executor trips GCC's -Walloc-zero, and warnings are errors.
    constexpr std::string_view kPrefix = "\"morph.jobs.";
    constexpr std::string_view kLetters = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    for (std::string_view const directory : {"include/morph/jobs", "include/morph/core", "src/jobs"}) {
        for (auto const& entry :
             std::filesystem::directory_iterator{std::filesystem::path{MORPH_SOURCE_ROOT} / directory}) {
            if (!entry.is_regular_file()) {
                continue;
            }
            std::ifstream file{entry.path()};
            std::string const text{std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
            for (auto at = text.find(kPrefix); at != std::string::npos; at = text.find(kPrefix, at + 1)) {
                auto const name = at + kPrefix.size();
                auto const end = text.find_first_not_of(kLetters, name);
                if (end != std::string::npos && end != name && text[end] == '"') {
                    codes.insert(text.substr(at + 1, end - at - 1));
                }
            }
        }
    }
    return codes;
}

/// The words of a state, of what waits, and of the question a retry asks.
constexpr auto kWords = std::to_array<std::string_view>(
    {"morph.jobs.state.queued", "morph.jobs.state.running", "morph.jobs.state.paused", "morph.jobs.state.succeeded",
     "morph.jobs.state.failed", "morph.jobs.state.cancelled", "morph.jobs.requested.pause",
     "morph.jobs.requested.cancel", "morph.jobs.mayRepeat.answer.repeat", "morph.jobs.mayRepeat.answer.cancel"});

}  // namespace

// Mutation: remove a row of the table, or give German the English text.
TEST_CASE("framework messages: every jobs key has words in English and German, in the ui/1 subset",
          "[ui][messages][jobs]") {
    std::set<std::string> keys = codesInSources();
    CHECK(keys.contains("morph.jobs.timeout"));    // src/jobs
    CHECK(keys.contains("morph.jobs.onlyAsJob"));  // the headers
    keys.insert(kWords.begin(), kWords.end());
    for (std::string const& key : keys) {
        INFO(key);
        auto const english = ui::frameworkMessage(key, "en");
        auto const german = ui::frameworkMessage(key, "de");
        REQUIRE(english);
        REQUIRE(german);
        CHECK(*english != *german);
        CHECK(ui::parseMessage(*english));
        CHECK(ui::parseMessage(*german));
        CHECK(ui::frameworkMessage(key, "de-AT") == german);
        CHECK(ui::frameworkMessage(key, "fr") == english);
        CHECK(ui::frameworkMessage(key, "den") == english);
    }
    CHECK_FALSE(ui::frameworkMessage("", "en"));
    CHECK_FALSE(ui::frameworkMessage("morph.jobs.nothing", "en"));
}

// Mutation: look the framework's message up first.
TEST_CASE("framework messages: the application's words win, for a refusal, a question and an answer",
          "[ui][messages][jobs]") {
    morph::model::Question question;
    question.code = "morph.jobs.mayRepeat";
    question.answers = {"repeat", "cancel"};
    ui::FormatContext format;
    format.locale = "en";
    CHECK(ui::messagePattern("morph.jobs.timeout", format) == "The job took too long.");
    CHECK(ui::questionText(question, format) == "This job may already have done part of its work. Run it again?");
    CHECK(ui::answerText(question, "repeat", format) == "Run again");
    CHECK(ui::answerText(question, "cancel", format) == "Do not run");
    format.translations = [](std::string_view key, std::string_view) -> std::optional<std::string> {
        return key.starts_with("morph.jobs.") ? std::optional<std::string>{"ours"} : std::nullopt;
    };
    CHECK(ui::messagePattern("morph.jobs.timeout", format) == "ours");
    CHECK(ui::questionText(question, format) == "ours");
    CHECK(ui::answerText(question, "repeat", format) == "ours");
}
