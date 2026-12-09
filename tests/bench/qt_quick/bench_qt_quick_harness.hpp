// SPDX-License-Identifier: Apache-2.0
//
// What the Qt Quick benchmarks share: one client on the Qt Quick backend in an offscreen 1,280 x 800 window, the
// timing of a frame, and the lookups of a mounted table.

#pragma once

#include <QCoreApplication>
#include <QImage>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <functional>
#include <memory>
#include <morph/reactive/testing/manual_scheduler.hpp>
#include <morph/ui/interpreter.hpp>
#include <morph/ui/mount.hpp>
#include <morph/ui/view.hpp>
#include <string>
#include <utility>

#include "qt_quick/qt_quick_harness.hpp"
#include "qt_quick/widget.hpp"
#include "ui_interpreter_support.hpp"

namespace bench::qt_quick {

using Clock = std::chrono::steady_clock;

/// Milliseconds from @p began to now.
/// @param began The start.
/// @return The time in milliseconds.
inline double millisSince(Clock::time_point began) {
    return std::chrono::duration<double, std::milli>(Clock::now() - began).count();
}

/// One client on the Qt Quick backend in a 1,280 x 800 window, over a scripted dispatcher.
struct Harness {
    morph::qt_quick::testing::Scene scene;
    morph::reactive::testing::ManualScheduler scheduler;
    morph::ui::Session session;
    morph::ui::testing::ScriptedDispatcher dispatcher{scene.owner()};
    morph::ui::Interpreter interpreter{session, dispatcher, morph::ui::InterpreterOptions{}};

    /// @param catalog The catalog facts the documents are loaded against.
    explicit Harness(morph::ui::Catalog catalog = {})
        : session{scene.runtime(), morph::ui::SessionOptions{.scheduler = &scheduler,
                                                             .clock = [this] { return scheduler.now(); },
                                                             .keepUnused = std::chrono::minutes{5},
                                                             .catalog = std::move(catalog),
                                                             .classify = {}}} {
        scene.window().resize(1280, 800);
        scene.settle();
    }

    /// Runs what the last step caused, and renders the frame.
    /// @return The time of that work in milliseconds.
    double frame() {
        auto const began = Clock::now();
        scene.owner().runAll();
        QCoreApplication::processEvents(QEventLoop::AllEvents);
        scene.owner().runAll();
        QCoreApplication::processEvents(QEventLoop::AllEvents);
        QImage const image = scene.window().grabWindow();
        auto const millis = millisSince(began);
        REQUIRE_FALSE(image.isNull());
        return millis;
    }

    /// Mounts @p document and shows it once.
    /// @param document The document's text.
    /// @param mounted Called when the screen exists and no Qt event has run since, for a measurement that has to
    ///        watch the events the mount queued.
    /// @return The screen, which keeps the document mounted while it lives.
    std::unique_ptr<morph::ui::Screen> mount(std::string const& document, std::function<void()> const& mounted = {}) {
        auto const loaded = morph::ui::testing::loadOrFail(document);
        auto screen = interpreter.mount(loaded, {}, scene.backend());
        REQUIRE(screen.has_value());
        if (mounted) {
            mounted();
        }
        scene.settle();
        static_cast<void>(frame());
        return std::move(*screen);
    }

    /// Clicks @p item at its centre as the window system would deliver the click.
    /// @param item The item.
    void tap(QQuickItem const& item) {
        QTest::mouseClick(&scene.window(), Qt::LeftButton, Qt::NoModifier,
                          morph::qt_quick::testing::Scene::centreOf(item));
    }

    /// The item of the widget with @p testId.
    /// @param testId The widget's test id.
    /// @return The item, which lives while the widget does.
    [[nodiscard]] static QQuickItem* itemOf(QString const& testId) {
        auto const* const widget = morph::qt_quick::detail::findWidget(testId);
        REQUIRE(widget != nullptr);
        QQuickItem* const item = widget->item();
        REQUIRE(item != nullptr);
        return item;
    }

    /// Clicks the widget with @p testId, runs everything the click causes and renders the frame.
    /// @param testId The widget's test id.
    /// @return The time from the click to the rendered frame in milliseconds.
    double clickTimed(QString const& testId) {
        QQuickItem const& item = *itemOf(testId);
        scene.settle();
        auto const began = Clock::now();
        tap(item);
        scene.settle();
        static_cast<void>(frame());
        return millisSince(began);
    }
};

}  // namespace bench::qt_quick
