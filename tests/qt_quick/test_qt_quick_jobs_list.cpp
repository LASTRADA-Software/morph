// SPDX-License-Identifier: Apache-2.0
//
// `ui::author::jobsList` on the Qt Quick backend: its rows show their words, and its buttons are reached and pressed
// with the keyboard alone.

#include <QCoreApplication>
#include <QQuickItem>
#include <QString>
#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <morph/reactive/testing/manual_scheduler.hpp>
#include <morph/ui/interpreter.hpp>
#include <string>

#include "qt_quick/kinds.hpp"
#include "qt_quick_harness.hpp"
#include "ui_interpreter_support.hpp"
#include "ui_jobs_list_support.hpp"

namespace ui = morph::ui;
namespace detail = morph::qt_quick::detail;
using morph::qt_quick::testing::Scene;
using ui::testing::exportJob;
using ui::testing::jobsReply;

// Mutation: leave the state's word out of the badge (the state is a colour alone). Mutation: draw the cancel button
// for an ended job too (Morph_CancelJob is sent for the ended job).
TEST_CASE("qt_quick jobs list: its rows show their words and its buttons are pressed from the keyboard",
          "[qt_quick][jobs]") {
    auto const screens = ui::testing::jobsScreens();
    Scene scene;
    morph::reactive::testing::ManualScheduler scheduler;
    ui::Session session{scene.runtime(), ui::SessionOptions{.scheduler = &scheduler,
                                                            .clock = [&scheduler] { return scheduler.now(); },
                                                            .keepUnused = std::chrono::minutes{5},
                                                            .catalog = screens.catalog(),
                                                            .classify = {}}};
    ui::testing::ScriptedDispatcher dispatcher{scene.owner()};
    ui::Interpreter interpreter{session, dispatcher, ui::InterpreterOptions{}};
    auto const mounted =
        interpreter.mount(ui::testing::loadOrFail(screens.find("jobs")->text, screens.catalog()), {}, scene.backend());
    REQUIRE(mounted.has_value());
    scene.settle();
    auto running = exportJob("a", "running");
    running.progress = {.done = 3, .total = 4};
    dispatcher.reply(dispatcher.last("Morph_ListJobs"), jobsReply({running, exportJob("b", "succeeded")}));
    scene.settle();

    auto const shows = [](std::string const& text) {
        return std::ranges::any_of(detail::liveWidgets(), [&](detail::ItemBase const* widget) {
            return widget->item() != nullptr && widget->item()->isVisible() && widget->shownText() == text;
        });
    };
    CHECK(shows("ExportOrders"));
    CHECK(shows("Running"));
    CHECK(shows("Done"));

    // Tab until the button says @p label, then Space. A header is a stop too, and Space there would sort.
    auto const pressFromKeyboard = [&](std::string const& label) {
        for (int stop = 0; stop < 40; ++stop) {
            scene.key(Qt::Key_Tab);
            QQuickItem const* const focused = scene.window().activeFocusItem();
            bool const reached = std::ranges::any_of(detail::liveWidgets(), [&](detail::ItemBase const* widget) {
                return focused != nullptr && widget->focusTarget() == focused && widget->shownText() == label;
            });
            if (reached) {
                scene.key(Qt::Key_Space);
                return;
            }
        }
        FAIL("Tab does not reach " << label);
    };
    pressFromKeyboard("Cancel");
    pressFromKeyboard("Dismiss");
    REQUIRE(dispatcher.count("Morph_CancelJob") == 1);
    CHECK(dispatcher.calls.at(dispatcher.last("Morph_CancelJob")).body == R"({"id":"a"})");
    REQUIRE(dispatcher.count("Morph_DismissJob") == 1);
    CHECK(dispatcher.calls.at(dispatcher.last("Morph_DismissJob")).body == R"({"id":"b"})");
}
