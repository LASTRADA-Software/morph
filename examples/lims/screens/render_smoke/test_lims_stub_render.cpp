// SPDX-License-Identifier: Apache-2.0
//
// The stub and lab screens' render smoke: each opened in the Qt Quick renderer, offscreen, through the generic
// client's source and shell, once at each width class. The testkit's smoke mounts each screen once at the window's
// default size; this one resizes the window before each mount, so the backend reports `compact` or `expanded` and the
// shell hands that class to the screen, as a user resizing the window would. It fails when a mount saw another class,
// on any problem the shell reports, and on any Qt warning, as the testkit's does. The `morph.layout` warning a
// container logs when its content is wider than it is one of those, so a screen that does not fit its window at any
// of the sizes below fails the smoke naming the container.

#include <QPointF>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QString>
#include <QtGlobal>
#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <expected>
#include <iterator>
#include <memory>
#include <morph/client/shell.hpp>
#include <morph/client/source.hpp>
#include <morph/qt_quick/frontend.hpp>
#include <morph/ui/frontend.hpp>
#include <string>
#include <string_view>
#include <testkit/db_fixture.hpp>
#include <testkit/render_smoke.hpp>
#include <utility>
#include <vector>

#include "lab_screens.hpp"
#include "lims_screens.hpp"
#include "stub/stub_screens.hpp"

namespace {

// Each width class and a window width in units inside it: below 80 units is compact, 108 and over expanded.
constexpr std::array<std::pair<std::string_view, double>, 2> kWidths{{{"compact", 60.0}, {"expanded", 180.0}}};

// The windows a screen is also shown in, in pixels: the expanded shell at a desktop's size, and a phone.
constexpr std::array<std::pair<std::string_view, std::pair<int, int>>, 2> kWindows{
    {{"expanded", {1000, 830}}, {"compact", {390, 844}}}};

// The window of the footer probe, in pixels: a phone.
constexpr int kProbeWidth = 390;
constexpr int kProbeHeight = 844;

// The review worksheet's window for the tag probe, in pixels: the width at which the mockups are drawn.
constexpr int kTagProbeWidth = 1215;
constexpr int kTagProbeHeight = 830;

// The Evaluation tag of the worksheet's second flagged result, which carries the longest verdict.
constexpr char const* kLongTag = "Out of trend: \u22120.7 % vs. last 5 lots";

// How long a mount waits for the backend to report the class its window was resized to.
constexpr int kResizeAttempts = 50;

// QGuiApplication keeps a reference to the count, so both live as long as the process.
int& argCount() {
    static int count = 1;
    return count;
}

char** argValues() {
    static std::array<char, 18> name{"lims_render_smoke"};
    static std::array<char*, 2> values{name.data(), nullptr};
    return values.data();
}

// The window the frontend shows and its engine, as `onEngine` hands them over.
struct ShownWindow {
    QQuickWindow* window = nullptr;
    QQmlEngine* engine = nullptr;
};

// The window's width in pixels for @p units of the engine's `Theme`.
int pixelsFor(QQmlEngine& engine, double units) {
    auto const* const theme = engine.singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
    double const unitWidth = theme != nullptr ? theme->property("unitWidth").toDouble() : 0.0;
    return static_cast<int>(std::ceil(units * unitWidth)) + 1;
}

// What the smoke saw: each mount is `screen@class`, the class being the one the backend reported as it mounted.
struct WidthReport {
    std::vector<std::string> expected;
    std::vector<std::string> mounted;
    std::vector<std::string> failures;
    // Where each mount began among the Qt warnings recorded so far, so a warning is reported with the screen, class
    // and window that logged it.
    std::vector<std::pair<std::size_t, std::string>> marks;
    int exitCode = -1;
    // The footer probe: the receipt page's Receive button at the probe window's size.
    bool footerFound = false;
    double footerBottom = 0.0;
    double windowHeight = 0.0;
    double unitHeight = 0.0;
    // The review probe: whether the longest Evaluation tag was found at 1215 px, and whether Qt Quick elided it.
    bool tagFound = false;
    bool tagElided = false;
};

// The first item under @p root whose object name is @p name, depth first.
// NOLINTNEXTLINE(misc-no-recursion): the walk follows the item tree to any depth.
QQuickItem* findItem(QQuickItem* root, QString const& name) {
    if (root->objectName() == name) {
        return root;
    }
    for (QQuickItem* child : root->childItems()) {
        if (QQuickItem* const found = findItem(child, name); found != nullptr) {
            return found;
        }
    }
    return nullptr;
}

// The first item under @p root that shows @p text and reports whether it is elided, depth first.
// NOLINTNEXTLINE(misc-no-recursion): the walk follows the item tree to any depth.
QQuickItem* findText(QQuickItem* root, QString const& text) {
    if (root->property("text").toString() == text && root->property("truncated").isValid()) {
        return root;
    }
    for (QQuickItem* child : root->childItems()) {
        if (QQuickItem* const found = findText(child, text); found != nullptr) {
            return found;
        }
    }
    return nullptr;
}

// Mounts each screen at each width in turn, one per settle period, and quits after the last.
class WidthSmokeShell final : public morph::ui::MountedShell {
public:
    WidthSmokeShell(morph::ui::AppContext& context, morph::ui::IViewBackend& backend, morph::client::Source& source,
                    ShownWindow const& shown, WidthReport& report)
        : _context{&context}, _backend{&backend}, _source{&source}, _shown{&shown}, _report{&report} {}

    ~WidthSmokeShell() override = default;
    WidthSmokeShell(WidthSmokeShell const&) = delete;
    WidthSmokeShell& operator=(WidthSmokeShell const&) = delete;
    WidthSmokeShell(WidthSmokeShell&&) = delete;
    WidthSmokeShell& operator=(WidthSmokeShell&&) = delete;

    void start(std::expected<morph::ui::Bundle, morph::ui::ConnectError> opened) {
        _opened = std::move(opened);
        if (!_opened) {
            _report->failures.push_back("the source did not open: " + _opened.error().message);
            _context->quit(1);
            return;
        }
        std::vector<std::string_view> screens = lims::screens::stubScreenIds();
        std::ranges::copy(lims::screens::labScreenIds(), std::back_inserter(screens));
        for (std::string_view const screenId : screens) {
            std::string const screen{screenId};
            for (auto const& [width, units] : kWidths) {
                _mounts.push_back(Mount{.screen = screen, .width = std::string{width}, .units = units});
                _report->expected.push_back(screen + "@" + std::string{width});
            }
            for (auto const& [width, size] : kWindows) {
                _mounts.push_back(Mount{.screen = screen, .width = std::string{width}, .pixels = size});
                _report->expected.push_back(screen + "@" + std::string{width});
            }
        }
        // The review page at the mockups' width, where its Evaluation tag is read, and at the desktop window's width,
        // where the smoke's layout warning fails the run if the worksheet's table scrolls sideways.
        _mounts.push_back(Mount{.screen = "lims.stub.review",
                                .width = "expanded",
                                .pixels = {kTagProbeWidth, kTagProbeHeight},
                                .tagProbe = true});
        _report->expected.emplace_back("lims.stub.review@expanded");
        // Last, so the window is left at the probe's size only after every other mount.
        _mounts.push_back(Mount{.screen = "lims.stub.receipt", .width = "compact", .units = 0.0, .probe = true});
        _report->expected.emplace_back("lims.stub.receipt@compact");
        next();
    }

private:
    struct Mount {
        std::string screen;
        std::string width;
        double units = 0.0;
        // The window's size in pixels, when the mount names one in place of a width in units.
        std::pair<int, int> pixels{0, 0};
        bool probe = false;
        bool tagProbe = false;
    };

    void next() {
        _shell.reset();
        if (_index == _mounts.size()) {
            _context->quit(0);
            return;
        }
        Mount const& mount = _mounts.at(_index++);
        if (mount.probe) {
            _shown->window->resize(kProbeWidth, kProbeHeight);
        } else if (mount.pixels.first > 0) {
            _shown->window->resize(mount.pixels.first, mount.pixels.second);
        } else {
            _shown->window->resize(pixelsFor(*_shown->engine, mount.units), 900);
        }
        awaitWidth(mount, 0);
    }

    // The backend reports the new class once the resized window has laid out; the shell reads it as it mounts.
    void awaitWidth(Mount const& mount, int attempt) {
        if (_backend->widthClass() != mount.width && attempt < kResizeAttempts) {
            later(std::chrono::milliseconds{10}, [this, &mount, attempt] { awaitWidth(mount, attempt + 1); });
            return;
        }
        std::string const label = mount.screen + "@" + mount.width + " " + std::to_string(_shown->window->width()) +
                                  "x" + std::to_string(_shown->window->height());
        if (auto const* const warnings = morph::examples::testing::detail::smokeWarnings(); warnings != nullptr) {
            _report->marks.emplace_back(warnings->size(), label);
        }
        _shell = morph::client::mountShell(
            *_context, *_backend, _opened, *_source,
            morph::client::ShellOptions{
                .startScreen = mount.screen,
                .onProblem =
                    [this, label](std::string const& problem) { _report->failures.push_back(label + ": " + problem); },
                .onMounted =
                    [this](std::string const& mounted) {
                        _report->mounted.push_back(mounted + "@" + _backend->widthClass());
                    }});
        later(std::chrono::milliseconds{200}, [this, &mount] {
            if (mount.probe) {
                probe();
            }
            if (mount.tagProbe) {
                probeTag();
            }
            next();
        });
    }

    // Reads where the receipt page's Receive button ended up in the probe window.
    void probe() {
        QQuickItem const* const button = findItem(_shown->window->contentItem(), QStringLiteral("receive"));
        _report->footerFound = button != nullptr;
        if (button == nullptr) {
            return;
        }
        _report->footerBottom = button->mapToScene(QPointF{0.0, button->height()}).y();
        _report->windowHeight = _shown->window->height();
        auto const* const theme =
            _shown->engine->singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
        _report->unitHeight = theme != nullptr ? theme->property("unitHeight").toDouble() : 0.0;
    }

    // Reads whether the review worksheet's longest Evaluation tag is shown whole.
    void probeTag() {
        QQuickItem const* const tag = findText(_shown->window->contentItem(), QString::fromUtf8(kLongTag));
        _report->tagFound = tag != nullptr;
        if (tag != nullptr) {
            _report->tagElided = tag->property("truncated").toBool();
        }
    }

    // Runs @p action after @p delay, posted from the timer rather than run in it: the action replaces the timer,
    // which must not be cancelled from inside its own callback.
    template <typename Action>
    void later(std::chrono::milliseconds delay, Action action) {
        _timer = _context->scheduler().after(delay, [this, action, alive = std::weak_ptr<bool>{_alive}] {
            _context->executor().post([action, alive] {
                if (auto const live = alive.lock(); live != nullptr) {
                    action();
                }
            });
        });
    }

    morph::ui::AppContext* _context;
    morph::ui::IViewBackend* _backend;
    morph::client::Source* _source;
    ShownWindow const* _shown;
    WidthReport* _report;
    std::expected<morph::ui::Bundle, morph::ui::ConnectError> _opened;
    std::vector<Mount> _mounts;
    std::size_t _index = 0;
    std::unique_ptr<morph::ui::MountedShell> _shell;
    std::shared_ptr<bool> _alive = std::make_shared<bool>(true);
    morph::ui::TimerHandle _timer;
};

WidthReport runWidthSmoke(morph::client::Source& source) {
    namespace detail = morph::examples::testing::detail;
    WidthReport report;
    std::vector<std::string> warnings;
    detail::smokeWarnings() = &warnings;
    QtMessageHandler const previous = qInstallMessageHandler(&detail::recordQtMessage);
    ShownWindow shown;
    morph::qt_quick::FrontendConfig config;
    config.title = "lims stub screens render smoke";
    config.onEngine = [&shown](QQmlEngine& engine, QQuickWindow& window) {
        shown.window = &window;
        shown.engine = &engine;
    };
    config.mountShell = [&source, &shown, &report](morph::ui::AppContext& context, morph::ui::IViewBackend& backend,
                                                   std::expected<morph::ui::Bundle, morph::ui::ConnectError> opened)
        -> std::unique_ptr<morph::ui::MountedShell> {
        auto shell = std::make_unique<WidthSmokeShell>(context, backend, source, shown, report);
        shell->start(std::move(opened));
        return shell;
    };
    morph::qt_quick::Frontend frontend{argCount(), argValues(), std::move(config)};
    report.exitCode = frontend.run(source);
    qInstallMessageHandler(previous);
    detail::smokeWarnings() = nullptr;
    for (std::size_t at = 0; at < warnings.size(); ++at) {
        std::string where;
        for (auto const& [first, label] : report.marks) {
            if (first <= at) {
                where = label;
            }
        }
        report.failures.push_back(where + ": " + warnings.at(at));
    }
    return report;
}

}  // namespace

TEST_CASE("lims stub and lab screens render smoke: each at both width classes, offscreen",
          "[lims-screens][stub][render-smoke]") {
    morph::ladder::testkit::DbFixture const fixture;
    morph::client::LocalSource source{
        morph::client::LocalApp{.name = "lims", .bundle = &lims::screens::bundle, .setUp = {}},
        morph::client::LocalSetup{.db = {}, .user = "tech"}};
    WidthReport const report = runWidthSmoke(source);
    CHECK(report.exitCode == 0);
    CHECK(report.expected.size() >= 4);
    CHECK(report.mounted == report.expected);
    // Last, so each failure is shown with the verdict.
    for (std::string const& failure : report.failures) {
        UNSCOPED_INFO(failure);
    }
    CHECK(report.failures.empty());
    // The compact receipt page is a pinned page in a switch case: its bottom bar sits at the window's bottom, so
    // "Receive" is on the screen at a phone's size. A case that does not stretch cuts the page short, and the bar
    // ends far above the bottom.
    REQUIRE(report.footerFound);
    CHECK(report.footerBottom <= report.windowHeight);
    // The page's padding is a few units.
    CHECK(report.footerBottom >= report.windowHeight - (4.0 * report.unitHeight));
    // At 1215 px the review worksheet's Evaluation column keeps its longest tag whole: Analyte and Change give width
    // before it does.
    REQUIRE(report.tagFound);
    CHECK_FALSE(report.tagElided);
}
