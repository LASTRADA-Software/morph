// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <QMessageLogContext>
#include <QString>
#include <QtGlobal>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <morph/client/shell.hpp>
#include <morph/client/source.hpp>
#include <morph/qt_quick/frontend.hpp>
#include <morph/ui/frontend.hpp>
#include <string>
#include <utility>
#include <vector>

/// @file
/// The render smoke of spec 4 §4: opens every screen of an application in the Qt Quick renderer, one after another,
/// and reports a source that did not open, a document that did not load, a refused mount, an interpreter diagnostic
/// and every Qt warning (a QML error, a component that failed to load). Header-only: a test that includes it links
/// `morph::qt_quick`; `morph::client` itself does not.

namespace morph::examples::testing {

/// @brief What a render smoke saw.
struct SmokeReport {
    /// @brief Whether the source delivered a bundle.
    bool opened = false;
    /// @brief The screens the source listed.
    std::vector<std::string> screens;
    /// @brief The screens that mounted, in order.
    std::vector<std::string> mounted;
    /// @brief Every problem, in order.
    std::vector<std::string> failures;
    /// @brief What `Frontend::run` returned.
    int exitCode = -1;

    /// @brief Whether every listed screen mounted, at least one did, and nothing went wrong.
    /// @return The verdict.
    [[nodiscard]] bool clean() const {
        return opened && !screens.empty() && mounted == screens && failures.empty() && exitCode == 0;
    }
};

/// @brief How long a render smoke gives each screen.
struct SmokeTimes {
    /// @brief How long each screen stays mounted, rendering, before the next.
    std::chrono::milliseconds settle{200};
    /// @brief How long a screen may take to mount before it is reported as not mounted.
    std::chrono::milliseconds mountWait{std::chrono::seconds{30}};
};

namespace detail {

/// @brief Where the message handler records Qt's warnings while a smoke runs.
inline std::vector<std::string>*& smokeWarnings() {
    static std::vector<std::string>* sink = nullptr;
    return sink;
}

inline void recordQtMessage(QtMsgType type, QMessageLogContext const& /*context*/, QString const& message) {
    if (type != QtDebugMsg && type != QtInfoMsg && smokeWarnings() != nullptr) {
        smokeWarnings()->push_back("Qt: " + message.toStdString());
    }
}

/// @brief Mounts each screen in turn, one per settle period, and quits when the last has been shown.
class SmokeShell final : public ui::MountedShell {
public:
    SmokeShell(ui::AppContext& context, ui::IViewBackend& backend, ::morph::client::Source& source,
               SmokeReport& report, SmokeTimes times)
        : _context{&context}, _backend{&backend}, _source{&source}, _report{&report}, _times{times} {}

    ~SmokeShell() override = default;
    SmokeShell(SmokeShell const&) = delete;
    SmokeShell& operator=(SmokeShell const&) = delete;
    SmokeShell(SmokeShell&&) = delete;
    SmokeShell& operator=(SmokeShell&&) = delete;

    void start(std::expected<ui::Bundle, ui::ConnectError> opened) {
        _opened = std::move(opened);
        _report->opened = _opened.has_value();
        if (!_opened) {
            _report->failures.push_back("the source did not open: " + _opened.error().message);
            _context->quit(1);
            return;
        }
        _report->screens = _source->screens();
        next();
    }

private:
    void next() {
        _shell.reset();
        if (_index == _report->screens.size()) {
            _context->quit(0);
            return;
        }
        std::string const screenId = _report->screens.at(_index++);
        _current = screenId;
        _mounted = false;
        ::morph::client::ShellOptions options;
        options.startScreen = screenId;
        options.onProblem = [this](std::string const& problem) { screenProblem(problem); };
        options.onMounted = [this](std::string const& mounted) { screenMounted(mounted); };
        _shell = ::morph::client::mountShell(*_context, *_backend, _opened, *_source, std::move(options));
        // A shell whose app declares a scope switcher mounts its start screen only once the switcher answers, which
        // can be well after `mountShell` returns. The settle period starts at the mount; until then the screen has
        // `mountWait` to appear, so a slow machine waits longer instead of skipping the screen.
        if (!_mounted) {
            arm(_times.mountWait, Expiry::MountWait);
        }
    }

    void screenProblem(std::string const& problem) { _report->failures.push_back(_current + ": " + problem); }

    void screenMounted(std::string const& screenId) {
        _report->mounted.push_back(screenId);
        if (screenId != _current || _mounted) {
            return;
        }
        _mounted = true;
        arm(_times.settle, Expiry::Settled);
    }

    enum class Expiry : std::uint8_t {
        /// The current screen has been shown for the settle period.
        Settled,
        /// The current screen did not mount in time.
        MountWait,
    };

    // Replaces the timer armed before. Posted from the timer, not run in it: `next` replaces the timer, which must
    // not be cancelled from inside its own callback.
    void arm(std::chrono::milliseconds delay, Expiry expiry) {
        _timer = _context->scheduler().after(delay, [this, alive = std::weak_ptr<bool>{_alive}, expiry] {
            _context->executor().post([this, alive, expiry] {
                if (auto const live = alive.lock(); live != nullptr) {
                    expired(expiry);
                }
            });
        });
    }

    void expired(Expiry expiry) {
        if (expiry == Expiry::MountWait) {
            _report->failures.push_back(_current + ": did not mount within " +
                                        std::to_string(_times.mountWait.count()) + " ms");
        }
        next();
    }

    ui::AppContext* _context;
    ui::IViewBackend* _backend;
    ::morph::client::Source* _source;
    SmokeReport* _report;
    SmokeTimes _times;
    std::expected<ui::Bundle, ui::ConnectError> _opened;
    std::size_t _index = 0;
    std::string _current;
    bool _mounted = false;
    std::unique_ptr<ui::MountedShell> _shell;
    std::shared_ptr<bool> _alive = std::make_shared<bool>(true);
    ui::TimerHandle _timer;
};

}  // namespace detail

/// @brief Runs a Qt Quick frontend over @p source and mounts every screen it lists, each for @p times' settle period.
/// @param argc   The argument count; `QGuiApplication` keeps a reference to it.
/// @param argv   The arguments.
/// @param source The source; the frontend opens and closes it.
/// @param times  How long each screen is shown, and how long it may take to mount.
/// @return The report.
[[nodiscard]] inline SmokeReport runRenderSmoke(int& argc, char** argv, ::morph::client::Source& source,
                                                SmokeTimes times = {}) {
    SmokeReport report;
    std::vector<std::string> warnings;
    detail::smokeWarnings() = &warnings;
    QtMessageHandler const previous = qInstallMessageHandler(&detail::recordQtMessage);
    qt_quick::FrontendConfig config;
    config.title = "render smoke";
    config.mountShell = [&source, &report, times](
                            ui::AppContext& context, ui::IViewBackend& backend,
                            std::expected<ui::Bundle, ui::ConnectError> opened) -> std::unique_ptr<ui::MountedShell> {
        auto shell = std::make_unique<detail::SmokeShell>(context, backend, source, report, times);
        shell->start(std::move(opened));
        return shell;
    };
    qt_quick::Frontend frontend{argc, argv, std::move(config)};
    report.exitCode = frontend.run(source);
    qInstallMessageHandler(previous);
    detail::smokeWarnings() = nullptr;
    for (std::string& warning : warnings) {
        report.failures.push_back(std::move(warning));
    }
    return report;
}

}  // namespace morph::examples::testing
