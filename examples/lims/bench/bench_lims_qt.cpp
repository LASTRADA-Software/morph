// SPDX-License-Identifier: Apache-2.0
//
// lims on the real renderer: the same application, in memory, mounted through the client's shell on Qt Quick in a
// 1,280 x 800 offscreen window with the software scene graph, and timed the way a user waits for it -- until the
// screen has rendered a frame. Hidden; run it by tag on a Release build:
//
//   ladder_lims_bench_qt "[.benchmark]"
//
// A frame is timed as the table benchmark of the Qt Quick backend times one: the polish, sync and render that
// QQuickWindow::grabWindow runs. Records go to MORPH_BENCH_OUT as suite `lims-qt`. Every interaction a scenario times
// is first REQUIREd to have taken effect.

#include <QCoreApplication>
#include <QEvent>
#include <QGuiApplication>
#include <QImage>
#include <QPointF>
#include <QPointer>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QString>
#include <QTest>
#include <algorithm>
#include <catch2/catch_message.hpp>
#include <catch2/catch_session.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <morph/client/shell.hpp>
#include <morph/client/source.hpp>
#include <morph/qt_quick/backend.hpp>
#include <morph/qt_quick/theme.hpp>
#include <morph/ui/frontend.hpp>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <testkit/fake_app_context.hpp>
#include <testkit/log_level.hpp>
#include <testkit/wait.hpp>
#include <thread>
#include <utility>
#include <vector>

#include "bench/bench_harness.hpp"
#include "bench_lims_world.hpp"
#include "lims_shell_parts.hpp"
#include "shell_screens.hpp"

namespace {

using Clock = std::chrono::steady_clock;
using lims::bench::World;
using morph::client::LocalApp;
using morph::client::LocalSetup;
using morph::ui::ParamMap;
using morph::ui::Value;

constexpr int kWarmup = 1;
constexpr int kMountRuns = 6;
constexpr int kFlowRuns = 5;

double millisSince(Clock::time_point began) {
    return std::chrono::duration<double, std::milli>(Clock::now() - began).count();
}

LocalApp limsApp() {
    LocalApp app{.name = "lims", .bundle = &lims::screens::bundle, .setUp = {}};
    app.setUp = [](LocalSetup const& setup) { lims::screens::prepareLocal(setup.user); };
    return app;
}

LocalSetup asUser() { return LocalSetup{.db = {}, .user = std::string{lims::bench::kUser}}; }

ParamMap paramsFor(std::string_view screen, std::int64_t sampleId) {
    if (screen == lims::screens::kLifecycle || screen == lims::screens::kResults || screen == lims::screens::kSample) {
        return ParamMap{{"sampleId", Value{sampleId}}};
    }
    return {};
}

std::size_t countItems(QQuickItem const& item) {
    std::size_t total = 1;
    for (QQuickItem const* const child : item.childItems()) {
        total += countItems(*child);
    }
    return total;
}

// NOLINTNEXTLINE(misc-no-recursion): an item tree, walked down.
QQuickItem* findItem(QQuickItem& root, QString const& testId) {
    for (QQuickItem* const child : root.childItems()) {
        if (child->objectName() == testId) {
            return child;
        }
        if (QQuickItem* const found = findItem(*child, testId); found != nullptr) {
            return found;
        }
    }
    return nullptr;
}

/// Frees what its scope handed to `deleteLater`. Only a running event loop does that by itself, and the benchmark
/// pumps events without one: a list's delegates, deleted later by Qt as their view goes, would outlive every mount.
struct DeferredDeletes {
    DeferredDeletes() = default;
    ~DeferredDeletes() { QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete); }
    DeferredDeletes(DeferredDeletes const&) = delete;
    DeferredDeletes& operator=(DeferredDeletes const&) = delete;
    DeferredDeletes(DeferredDeletes&&) = delete;
    DeferredDeletes& operator=(DeferredDeletes&&) = delete;
};

// NOLINTNEXTLINE(misc-no-recursion): an item tree, walked down.
void watchItems(QQuickItem& item, std::vector<QPointer<QQuickItem>>& into) {
    into.emplace_back(&item);
    for (QQuickItem* const child : item.childItems()) {
        watchItems(*child, into);
    }
}

/// One screen of lims on Qt Quick: the source, the shell and the window, driven by test id like the screen harness.
class QtRig {
public:
    QtRig(LocalApp const& app, std::string const& screenId, ParamMap params, LocalSetup setup)
        : _source{app, std::move(setup)} {
        _window.resize(1280, 800);
        _window.contentItem()->setSize(_window.size());
        _window.show();
        _backend = std::make_unique<morph::qt_quick::Backend>(_engine, *_window.contentItem());
        std::optional<std::expected<morph::ui::Bundle, morph::ui::ConnectError>> opened;
        _source.open(_context, [&opened](std::expected<morph::ui::Bundle, morph::ui::ConnectError> result) {
            opened = std::move(result);
        });
        REQUIRE(pump([&opened] { return opened.has_value(); }));
        auto bundle = std::move(opened).value();
        REQUIRE(bundle.has_value());
        for (std::string const& problem : morph::qt_quick::applyBundleTheme(_engine, bundle->themes, bundle->icons)) {
            _problems.push_back(problem);
        }
        _shell = morph::client::mountShell(
            _context, *_backend, std::move(bundle), _source,
            morph::client::ShellOptions{
                .startScreen = screenId,
                .startParams = std::move(params),
                .onProblem = [this](std::string const& problem) { _problems.push_back(problem); },
                .onMounted = [this](std::string const& mounted) { _mounted.push_back(mounted); }});
        REQUIRE(pump([this] { return !_mounted.empty(); }));
    }

    ~QtRig() {
        _shell.reset();
        _source.close();
        pump([] { return false; }, std::chrono::milliseconds{20});
    }
    QtRig(QtRig const&) = delete;
    QtRig& operator=(QtRig const&) = delete;
    QtRig(QtRig&&) = delete;
    QtRig& operator=(QtRig&&) = delete;

    /// Runs the owner's tasks and Qt's events until `done` holds.
    template <typename Pred>
    bool pump(Pred done, std::chrono::milliseconds budget = std::chrono::milliseconds{5000}) {
        auto const deadline = Clock::now() + budget;
        while (!done()) {
            if (Clock::now() >= deadline) {
                return false;
            }
            bool const ran = _context.owner().runOnce();
            QCoreApplication::processEvents(QEventLoop::AllEvents);
            if (ran) {
                _lastTask = Clock::now();
            } else {
                std::this_thread::sleep_for(std::chrono::microseconds{50});
            }
        }
        return true;
    }

    /// Pumps until no task has run for `quiet`; the milliseconds from `since` to the last one.
    double settle(Clock::time_point since, std::chrono::milliseconds quiet = std::chrono::milliseconds{60}) {
        _lastTask = Clock::now();
        static_cast<void>(pump([&] { return Clock::now() - _lastTask >= quiet; }, std::chrono::seconds{30}));
        return std::chrono::duration<double, std::milli>(_lastTask - since).count();
    }

    /// Renders a frame and returns the milliseconds it took.
    double frame() {
        auto const began = Clock::now();
        QImage const image = _window.grabWindow();
        double const millis = millisSince(began);
        REQUIRE_FALSE(image.isNull());
        // A frame that rendered nothing would time an empty scene: more than one colour must be on it.
        bool varied = false;
        for (int y = 0; y < image.height() && !varied; y += 4) {
            for (int x = 0; x < image.width() && !varied; x += 4) {
                varied = image.pixel(x, y) != image.pixel(0, 0);
            }
        }
        REQUIRE(varied);
        return millis;
    }

    [[nodiscard]] QQuickItem* find(std::string_view testId) {
        return findItem(*_window.contentItem(),
                        QString::fromUtf8(testId.data(), static_cast<qsizetype>(testId.size())));
    }

    [[nodiscard]] QQuickItem& require(std::string_view testId) {
        QQuickItem* const item = find(testId);
        INFO("no item with test id " << testId);
        REQUIRE(item != nullptr);
        return *item;
    }

    [[nodiscard]] std::string text(std::string_view testId) {
        QQuickItem* const item = find(testId);
        return item == nullptr ? std::string{} : item->property("text").toString().toStdString();
    }

    void click(std::string_view testId) {
        QQuickItem& item = require(testId);
        QTest::mouseClick(&_window, Qt::LeftButton, {},
                          item.mapToScene(QPointF{item.width() / 2, item.height() / 2}).toPoint());
    }

    /// Focuses the input and enters `value` as one key event, as an input method commits a composition.
    void type(std::string_view testId, std::string const& value) {
        click(testId);
        QTest::sendKeyEvent(QTest::Click, &_window, Qt::Key_unknown, QString::fromStdString(value), Qt::NoModifier);
    }

    [[nodiscard]] std::size_t items() { return countItems(*_window.contentItem()); }
    [[nodiscard]] std::vector<std::string> const& problems() const { return _problems; }
    [[nodiscard]] std::vector<std::string> const& mounted() const { return _mounted; }

    /// Every item of the window, to tell after the rig is gone whether it took them all with it.
    [[nodiscard]] std::vector<QPointer<QQuickItem>> watched() {
        std::vector<QPointer<QQuickItem>> items;
        watchItems(*_window.contentItem(), items);
        return items;
    }

private:
    // First, so it goes last: the engine and the window delete items later too.
    DeferredDeletes _deletes;
    morph::examples::testing::FakeAppContext _context;
    QQmlEngine _engine;
    QQuickWindow _window;
    morph::client::LocalSource _source;
    std::unique_ptr<morph::qt_quick::Backend> _backend;
    std::unique_ptr<morph::ui::MountedShell> _shell;
    std::vector<std::string> _problems;
    std::vector<std::string> _mounted;
    Clock::time_point _lastTask = Clock::now();
};

morph::bench::Case caseOf(World const& world, std::string const& name, std::size_t samples) {
    morph::bench::Case bench{"lims-qt", name};
    bench.param("samples", samples).param("store", world.store.name);
    return bench;
}

void requireClean(QtRig const& rig) {
    for (std::string const& problem : rig.problems()) {
        UNSCOPED_INFO(problem);
    }
    REQUIRE(rig.problems().empty());
}

/// Mounts each screen on a fresh window and times the first frame.
void benchFirstFrames(World const& world, std::size_t samples) {
    for (std::string const& screen : lims::screens::allScreenIds()) {
        std::vector<double> firstFrame;
        std::vector<double> grab;
        std::size_t items = 0;
        std::vector<QPointer<QQuickItem>> previous;
        for (int run = 0; run < kWarmup + kMountRuns; ++run) {
            // A mount that left items behind would grow the process by them with every later one.
            REQUIRE(std::ranges::count_if(previous, [](auto const& item) { return !item.isNull(); }) == 0);
            auto const began = Clock::now();
            QtRig rig{limsApp(), screen, paramsFor(screen, world.openSample), asUser()};
            double const settled = rig.settle(began);
            double const rendered = rig.frame();
            double const total = settled + rendered;
            REQUIRE(rig.mounted().back() == screen);
            requireClean(rig);
            // A mount that drew nothing would time a blank window.
            REQUIRE(rig.items() > 50);
            if (run >= kWarmup) {
                firstFrame.push_back(total);
                grab.push_back(rendered);
                items = rig.items();
            }
            previous = rig.watched();
        }
        auto bench = caseOf(world, "first frame " + screen, samples);
        bench.time("first frame", firstFrame);
        bench.time("frame", grab);
        bench.count("items", static_cast<double>(items));
        std::println("first frame {:<22} items {:>5}  first frame {:>8.2f} ms  frame {:>7.2f} ms", screen, items,
                     morph::bench::summarize(firstFrame).median, morph::bench::summarize(grab).median);
    }
}

/// A flow on Qt Quick: each step's time to take effect, then the frame it needs.
class Flow {
public:
    explicit Flow(QtRig& rig) : _rig{&rig} {}

    void step(std::string const& name, std::function<void()> const& act, std::function<bool()> const& done) {
        auto const began = Clock::now();
        act();
        bool const took = _rig->pump(done);
        double const millis = millisSince(began);
        INFO("step: " << name);
        requireClean(*_rig);
        REQUIRE(took);
        static_cast<void>(_rig->settle(began));
        _names.push_back(name);
        _steps.push_back(millis);
        _frames.push_back(_rig->frame());
    }

    std::vector<std::string> _names;
    std::vector<double> _steps;
    std::vector<double> _frames;

private:
    QtRig* _rig;
};

class FlowResults {
public:
    void add(Flow const& flow) {
        if (_steps.empty()) {
            _steps.resize(flow._steps.size());
            _frames.resize(flow._steps.size());
            _names = flow._names;
        }
        REQUIRE(flow._steps.size() == _steps.size());
        for (std::size_t step = 0; step < _steps.size(); ++step) {
            _steps[step].push_back(flow._steps[step]);
            _frames[step].push_back(flow._frames[step]);
        }
    }

    void write(World const& world, std::size_t samples, std::string const& name) const {
        auto bench = caseOf(world, name, samples);
        std::println("{} (samples {})", name, samples);
        for (std::size_t step = 0; step < _steps.size(); ++step) {
            bench.time("step " + std::to_string(step + 1) + " " + _names[step], _steps[step]);
            bench.time("frame " + std::to_string(step + 1) + " " + _names[step], _frames[step]);
            std::println("    {:<28} step {:>8.2f} ms  frame {:>7.2f} ms", _names[step],
                         morph::bench::summarize(_steps[step]).median, morph::bench::summarize(_frames[step]).median);
        }
    }

private:
    std::vector<std::string> _names;
    std::vector<std::vector<double>> _steps;
    std::vector<std::vector<double>> _frames;
};

/// Opens @p module in the navigator unless the entry of @p screen shows already, outside any step's time: a hidden
/// entry takes no click.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the module, then the screen it lists, as `NavigatorStop` has them.
void openModuleOf(QtRig& rig, std::string_view module, std::string_view screen) {
    std::string const entry = "nav_" + std::string{screen};
    if (!rig.require(entry).isVisible()) {
        rig.click("nav_module_" + std::string{module});
        static_cast<void>(rig.settle(Clock::now()));
        // The entries are laid out by the frame, and a click goes to where the entry is.
        static_cast<void>(rig.frame());
    }
    INFO("navigator entry of " << screen);
    REQUIRE(rig.require(entry).isVisible());
}

void benchNavigationFlow(World const& world, std::size_t samples) {
    FlowResults results;
    for (int run = 0; run < kWarmup + kFlowRuns; ++run) {
        QtRig rig{limsApp(), std::string{lims::screens::kRegister}, {}, asUser()};
        static_cast<void>(rig.settle(Clock::now()));
        static_cast<void>(rig.frame());
        Flow flow{rig};
        for (auto const& [module, screen] : lims::bench::kNavigatorWalk) {
            std::string const id{screen};
            openModuleOf(rig, module, id);
            flow.step(
                "open " + id, [&] { rig.click("nav_" + id); }, [&rig, id] { return rig.mounted().back() == id; });
        }
        if (run >= kWarmup) {
            results.add(flow);
        }
    }
    results.write(world, samples, "flow: walk the navigator");
}

void benchLifecycleFlow(World const& world, std::size_t samples) {
    FlowResults results;
    for (int run = 0; run < kWarmup + kFlowRuns; ++run) {
        std::int64_t const sampleId = lims::bench::writeSample(world, 600000 + static_cast<std::size_t>(run),
                                                               {.results = 2, .inProgress = true});
        QtRig rig{limsApp(), std::string{lims::screens::kLifecycle}, paramsFor(lims::screens::kLifecycle, sampleId),
                  asUser()};
        static_cast<void>(rig.settle(Clock::now()));
        INFO("header: " << rig.text("header"));
        REQUIRE(rig.text("header").find("InProgress") != std::string::npos);
        static_cast<void>(rig.frame());
        Flow flow{rig};
        flow.step(
            "submit for verification", [&] { rig.click("submit"); },
            [&] { return rig.text("header").find("InProgress") == std::string::npos; });
        lims::bench::verifyAll(sampleId);
        flow.step(
            "publish", [&] { rig.click("publish"); },
            [&] { return rig.text("header").find("Published") != std::string::npos; });
        if (run >= kWarmup) {
            results.add(flow);
        }
    }
    results.write(world, samples, "flow: submit and publish a sample");
}

void benchCaptureFlow(World const& world, std::size_t samples) {
    FlowResults results;
    for (int run = 0; run < kWarmup + kFlowRuns; ++run) {
        std::int64_t const sampleId = lims::bench::writeSample(world, 500000 + static_cast<std::size_t>(run),
                                                               {.results = 0, .inProgress = true});
        QtRig rig{limsApp(), std::string{lims::screens::kResults}, paramsFor(lims::screens::kResults, sampleId),
                  asUser()};
        static_cast<void>(rig.settle(Clock::now()));
        REQUIRE(rig.pump([&] { return rig.find("field_value") != nullptr; }));
        static_cast<void>(rig.frame());
        Flow flow{rig};
        flow.step(
            "type the analysis and a reading",
            [&] {
                rig.type("field_analysisVersionId", std::to_string(*world.analyses.front()));
                rig.type("field_value", "1.25");
            },
            [&] {
                QQuickItem* const submit = rig.find("form_submit");
                return submit != nullptr && submit->isEnabled();
            });
        flow.step(
            "capture the result", [&] { rig.click("form_submit"); }, [&] { return rig.find("recapture") != nullptr; });
        if (run >= kWarmup) {
            results.add(flow);
        }
    }
    results.write(world, samples, "flow: capture a result");
}

void benchAll(World const& world, std::size_t samples) {
    std::println("\n== lims qt benchmark: {} extra samples, store {} ==", samples, world.store.name);
    benchFirstFrames(world, samples);
    benchNavigationFlow(world, samples);
    benchLifecycleFlow(world, samples);
    benchCaptureFlow(world, samples);
}

}  // namespace

TEST_CASE("lims qt benchmark: the application in memory", "[.benchmark][lims-qt]") {
    World world;
    static_cast<void>(lims::bench::openWorld(world));
    benchAll(world, 0);
    std::size_t const kGrow = lims::bench::extraSamplesWanted();
    static_cast<void>(lims::bench::grow(world, kGrow));
    benchAll(world, kGrow);
}

int main(int argc, char* argv[]) {
    // The offscreen platform and the software scene graph: the figures need no display or GPU, and run.py needs no
    // environment of its own. A value already in the environment wins.
    if (!qEnvironmentVariableIsSet("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }
    if (!qEnvironmentVariableIsSet("QT_QUICK_BACKEND")) {
        qputenv("QT_QUICK_BACKEND", "software");
    }
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
    QGuiApplication const app{argc, argv};
    Catch::Session session;
    int const result = morph::testkit::runSession(session, argc, argv);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QCoreApplication::processEvents(QEventLoop::AllEvents);
    return result;
}
