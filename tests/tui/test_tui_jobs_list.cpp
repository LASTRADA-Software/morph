// SPDX-License-Identifier: Apache-2.0
//
// `ui::author::jobsList` on the terminal backend: its rows are drawn with their words, and its buttons are reached and
// pressed with the keyboard alone.

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <core/net/PlatformLoop.hpp>
#include <core/tui/KeyCode.hpp>
#include <core/tui/MockTerminalOutput.hpp>
#include <core/tui/Screen.hpp>
#include <core/tui/Terminal.hpp>
#include <core/tui/TestHelpers.hpp>
#include <memory>
#include <morph/reactive/runtime.hpp>
#include <morph/reactive/testing/manual_scheduler.hpp>
#include <morph/tui/backend.hpp>
#include <morph/tui/loop_executor.hpp>
#include <morph/ui/interpreter.hpp>
#include <string>
#include <string_view>

#include "tui_harness.hpp"
#include "ui_interpreter_support.hpp"
#include "ui_jobs_list_support.hpp"

namespace ui = morph::ui;
using core::tui::KeyCode;
using ui::testing::exportJob;
using ui::testing::jobsReply;

// Mutation: leave the state's word out of the badge (the state is a colour alone). Mutation: draw the cancel button
// for an ended job too (the keyboard reaches the wrong button first, and Morph_CancelJob is sent for the ended job).
TEST_CASE("tui jobs list: its rows are drawn in words and its buttons pressed from the keyboard", "[tui][jobs]") {
    auto const screens = ui::testing::jobsScreens();
    core::net::PlatformLoop loop;
    morph::tui::LoopExecutor executor{loop};
    morph::reactive::Runtime runtime{executor};
    morph::reactive::testing::ManualScheduler scheduler;
    ui::Session session{runtime, ui::SessionOptions{.scheduler = &scheduler,
                                                    .clock = [&scheduler] { return scheduler.now(); },
                                                    .keepUnused = std::chrono::minutes{5},
                                                    .catalog = screens.catalog(),
                                                    .classify = {}}};
    ui::testing::ScriptedDispatcher dispatcher{executor};
    core::tui::Terminal terminal{std::make_unique<core::tui::MockTerminalOutput>(140, 40)};
    core::tui::Screen screen{terminal};
    morph::tui::Backend backend{screen};
    ui::Interpreter interpreter{session, dispatcher, ui::InterpreterOptions{}};
    auto const settle = [&] {
        static_cast<void>(loop.runUntilIdle());
        backend.fit();
        screen.draw();
    };
    auto const mounted =
        interpreter.mount(ui::testing::loadOrFail(screens.find("jobs")->text, screens.catalog()), {}, backend);
    REQUIRE(mounted.has_value());
    settle();
    auto running = exportJob("a", "running");
    running.progress = {.done = 3, .total = 4};
    dispatcher.reply(dispatcher.last("Morph_ListJobs"), jobsReply({running, exportJob("b", "succeeded")}));
    settle();

    std::string drawn;
    for (std::string const& row : morph::tui::testing::rowsOf(screen)) {
        drawn += row + "\n";
    }
    INFO(drawn);
    CHECK(drawn.contains("ExportOrders"));
    CHECK(drawn.contains("Running"));
    CHECK(drawn.contains("Done"));
    CHECK(drawn.contains("Cancel"));
    CHECK(drawn.contains("Dismiss"));

    backend.focusFirst();
    settle();
    for (int stop = 0; stop < 20 && dispatcher.count("Morph_DismissJob") == 0; ++stop) {
        static_cast<void>(screen.dispatchEvent(core::tui::test::specialKey(KeyCode::Enter)));
        settle();
        backend.focusNext();  // what the frontend does on Tab
        settle();
    }
    REQUIRE(dispatcher.count("Morph_CancelJob") == 1);
    CHECK(dispatcher.calls.at(dispatcher.last("Morph_CancelJob")).body == R"({"id":"a"})");
    REQUIRE(dispatcher.count("Morph_DismissJob") == 1);
    CHECK(dispatcher.calls.at(dispatcher.last("Morph_DismissJob")).body == R"({"id":"b"})");
}
