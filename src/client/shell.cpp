// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <morph/client/shell.hpp>
#include <morph/core/detail/utf8_validator.hpp>
#include <morph/core/wire.hpp>
#include <morph/reactive/scheduler.hpp>
#include <morph/reactive/signal.hpp>
#include <morph/ui/catalogue.hpp>
#include <morph/ui/chat/client.hpp>
#include <morph/ui/chat/conversations.hpp>
#include <morph/ui/chat/panel.hpp>
#include <morph/ui/client_ids.hpp>
#include <morph/ui/custom_screen_chrome.hpp>
#include <morph/ui/custom_screen_controller.hpp>
#include <morph/ui/custom_screen_sync.hpp>
#include <morph/ui/dev_reload.hpp>
#include <morph/ui/document.hpp>
#include <morph/ui/explorer.hpp>
#include <morph/ui/host.hpp>
#include <morph/ui/host_vocabulary.hpp>
#include <morph/ui/inspector.hpp>
#include <morph/ui/interpreter.hpp>
#include <morph/ui/locale_table.hpp>
#include <morph/ui/mount.hpp>
#include <morph/ui/navigator.hpp>
#include <morph/ui/route_history.hpp>
#include <morph/ui/service_client.hpp>
#include <morph/ui/shell_frame.hpp>
#include <morph/ui/shell_parts.hpp>
#include <morph/ui/shell_parts_binding.hpp>
#include <morph/ui/shell_parts_model.hpp>
#include <morph/ui/tour_card.hpp>
#include <morph/ui/tour_sync.hpp>
#include <morph/ui/tours.hpp>
#include <morph/ui/view.hpp>
#include <morph/ui/workspace.hpp>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "../ui/shown_failure.hpp"

namespace morph::client {

namespace {

// How often a development shell polls the source's digest (spec 5 §12).
constexpr std::chrono::seconds kDevPollEvery{1};

// The explorer's screen id, and the host screen it names.
constexpr std::string_view kExplorer = "explorer";

/// The library's document host, with `navigate` and a screen that closed itself handed to the shell, and the call of a
/// navigation that mounted nothing settled by it.
class Host final : public ui::DocumentScreenHost {
public:
    Host(ui::Session& session, ui::Dispatcher& dispatcher, ui::DocumentScreenHostOptions options,
         std::function<void(ui::NavigateRequest)> navigate, std::function<void(ui::ScreenHandle&)> closed)
        : DocumentScreenHost{session, dispatcher, std::move(options)},
          _navigate{std::move(navigate)},
          _closed{std::move(closed)} {}

    void onNavigate(std::string_view screenId, ui::ParamMap const& params) override {
        _navigate(ui::NavigateRequest{
            .screen = std::string{screenId}, .route = {}, .params = ui::Value{params}, .as = {}, .call = false});
    }

    void onNavigate(ui::NavigateRequest const& request) override { _navigate(request); }

    void onScreenClosed(ui::ScreenHandle& screen) override { _closed(screen); }

    using DocumentScreenHost::settleCall;

private:
    std::function<void(ui::NavigateRequest)> _navigate;
    std::function<void(ui::ScreenHandle&)> _closed;
};

/// A navigation's params, as a record.
ui::ParamMap paramsOf(ui::NavigateRequest const& request) {
    ui::ValueRecord const* const params = request.params.asRecord();
    return params == nullptr ? ui::ParamMap{} : *params;
}

// notify's role ("info", "success", "warning", "error"; empty for the default) as a Tone, matching Banner::tone's
// own default for an unknown or empty role.
ui::Tone roleToTone(std::string const& role) {
    if (role == "success") {
        return ui::Tone::Ok;
    }
    if (role == "warning") {
        return ui::Tone::Warn;
    }
    if (role == "error") {
        return ui::Tone::Err;
    }
    return ui::Tone::Info;
}

// A document's names are UTF-8, and a `std::filesystem::path` built from a `std::string`, or read back with
// `string()`, uses the ANSI code page on Windows: names cross between the two only through `std::u8string`.
std::filesystem::path pathFromUtf8(std::string_view utf8) {
    return std::filesystem::path{std::u8string{utf8.begin(), utf8.end()}};
}

std::string utf8Of(std::filesystem::path const& path) {
    std::u8string const text = path.u8string();
    return std::string{text.begin(), text.end()};
}

// @p text with each byte that starts no valid UTF-8 sequence replaced by U+FFFD: a file name from an old archive or
// share may hold one, and a request carrying it is not valid UTF-8, which the wire refuses.
std::string validUtf8(std::string_view text) {
    if (morph::wire::detail::isValidUtf8(text)) {
        return std::string{text};
    }
    std::string out;
    out.reserve(text.size());
    std::size_t offset = 0;
    while (offset < text.size()) {
        auto const lead = static_cast<unsigned char>(text.at(offset));
        std::size_t length = 1;
        if (lead >= 0xF0U) {
            length = 4;
        } else if (lead >= 0xE0U) {
            length = 3;
        } else if (lead >= 0xC0U) {
            length = 2;
        }
        std::string_view const sequence = text.substr(offset, length);
        if (sequence.size() == length && morph::wire::detail::isValidUtf8(sequence)) {
            out.append(sequence);
            offset += length;
        } else {
            out.append("\xEF\xBF\xBD");
            ++offset;
        }
    }
    return out;
}

/// The path a picked file is: the path itself, or the first of a pick of several.
std::optional<std::filesystem::path> pickedPath(ui::Value const& file) {
    ui::ValueList const* const list = file.asList();
    ui::Value const& first = list != nullptr && !list->empty() ? list->front() : file;
    if (std::string const* const path = first.asString(); path != nullptr && !path->empty()) {
        return pathFromUtf8(*path);
    }
    return std::nullopt;
}

/// How many files of one name the downloads directory takes.
constexpr std::size_t kMaxDownloadCopies = 10000;

/// @p leaf as a name Windows takes for a file: `:` would name a stream of another file, the other reserved characters
/// and a device's name no file at all, and a trailing dot or space is dropped from the name.
[[nodiscard]] std::string windowsLeaf(std::string leaf) {
    for (char& character : leaf) {
        if (static_cast<unsigned char>(character) < 0x20U || std::string_view{"<>:\"/\\|?*"}.contains(character)) {
            character = '_';
        }
    }
    while (!leaf.empty() && (leaf.back() == '.' || leaf.back() == ' ')) {
        leaf.pop_back();
    }
    std::string stem = leaf.substr(0, leaf.find('.'));
    std::ranges::transform(stem, stem.begin(), [](char character) {
        return character >= 'a' && character <= 'z' ? static_cast<char>(character - 'a' + 'A') : character;
    });
    bool const numbered = stem.size() == 4 && (stem.starts_with("COM") || stem.starts_with("LPT")) &&
                          stem.back() >= '0' && stem.back() <= '9';
    if (numbered || stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL") {
        leaf.insert(0, "_");
    }
    return leaf;
}

/// Whether a file's name is held to what Windows takes.
#ifdef _WIN32
constexpr bool kWindowsNames = true;
#else
constexpr bool kWindowsNames = false;
#endif

/// Writes @p bytes under the suggested name, else @p own, in @p directory, and answers the saved path. Only the name's
/// last component is kept: a file never lands outside the downloads directory. A file already there stays: the new one
/// gets the first free name, "report (1).csv" beside "report.csv". The bytes are written beside it first, so a write
/// that fails leaves nothing under a name that reads as the download.
std::expected<ui::Value, std::string> save(std::filesystem::path const& directory, std::string const& suggested,
                                           // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): names, then bytes.
                                           std::string const& own, std::string const& bytes) {
    std::string const& name = suggested.empty() ? own : suggested;
    // The last component first: the characters replaced must not hide a separator.
    auto const leaf = kWindowsNames ? pathFromUtf8(windowsLeaf(name.substr(name.find_last_of("/\\") + 1)))
                                    : pathFromUtf8(name).filename();
    auto const target = directory / (leaf.empty() ? std::filesystem::path{"download"} : leaf);
    std::error_code error;
    std::filesystem::path partial;
    for (std::size_t at = 0; at == 0 || std::filesystem::exists(partial, error); ++at) {
        partial = directory / (".morph-download-" + std::to_string(at) + ".part");
    }
    {
        std::ofstream out{partial, std::ios::binary};
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        // The last bytes reach the file only when the stream is flushed: a full disk or a lost share fails there.
        out.close();
        if (!out) {
            std::filesystem::remove(partial, error);
            return std::unexpected("cannot write " + utf8Of(target));
        }
    }
    std::filesystem::path chosen = target;
    for (std::size_t copy = 1; copy <= kMaxDownloadCopies; ++copy) {
        // A hard link is refused when the name is taken, so two saves at once never share one.
        std::filesystem::create_hard_link(partial, chosen, error);
        std::error_code taken;
        if (error && !std::filesystem::exists(std::filesystem::symlink_status(chosen, taken))) {
            // A file system without hard links: the name was free a moment ago.
            std::filesystem::rename(partial, chosen, error);
        }
        if (!error) {
            std::filesystem::remove(partial, taken);
            return ui::Value{utf8Of(chosen)};
        }
        if (!std::filesystem::exists(std::filesystem::symlink_status(chosen, taken))) {
            break;
        }
        std::filesystem::path numbered = target.stem();
        numbered += " (" + std::to_string(copy) + ")";
        numbered += target.extension();
        chosen = directory / numbered;
    }
    std::filesystem::remove(partial, error);
    return std::unexpected("cannot write " + utf8Of(target));
}

/// Reads the regular file at @p path whole; a folder, a device or a read that ends early is refused.
std::expected<std::string, std::string> readWhole(std::filesystem::path const& path) {
    std::string const refused = "cannot read " + utf8Of(path);
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error)) {
        return std::unexpected(refused);
    }
    std::uintmax_t const size = std::filesystem::file_size(path, error);
    std::ifstream input{path, std::ios::binary};
    if (error || !input) {
        return std::unexpected(refused);
    }
    std::string bytes{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
    if (bytes.size() != size || input.bad()) {
        return std::unexpected(refused);
    }
    return bytes;
}

/// The platform the client was built for, as `{"env": "platform"}` reads it.
constexpr std::string_view platformName() noexcept {
// `#elifdef` is C++23 preprocessor syntax that nothing else in the tree relies on, so this chain keeps `#elif
// defined`.
// NOLINTBEGIN(readability-use-concise-preprocessor-directives)
#if defined(__EMSCRIPTEN__)
    return "web";
#elif defined(__ANDROID__)
    return "android";
#elif defined(__APPLE__)
    return "macos";
#elif defined(_WIN32)
    return "windows";
#elif defined(__linux__)
    return "linux";
#else
    return "unknown";
#endif
    // NOLINTEND(readability-use-concise-preprocessor-directives)
}

class Shell final : public ui::MountedShell {
public:
    Shell(ui::AppContext& context, ui::IViewBackend& backend, ShellOptions options)
        : _context{&context}, _backend{&backend}, _options{std::move(options)} {}

    // NOLINTNEXTLINE(bugprone-exception-escape): the tour card's refresh compares host values, which never hold a valueless variant; a failure in teardown has no recovery.
    ~Shell() override {
        *_alive = false;
        if (_source != nullptr) {
            _source->setAsker({});
        }
        _backend->setOnWidthClass({});
        _backend->setOnSurface({});
        _chatPanel.reset();
        resetTours();
        // The head row's own mount first, since it is built from the Workspace's data and lives in the ShellFrame;
        // then the tabs, then the app document's root the tabs read, then the frame they sit in. The root goes before
        // the document host, whose interpreter runs its onUnmount.
        resetHead();
        resetParts();
        _badges.reset();
        if (_customChrome) {
            _customChrome->attach(nullptr);
        }
        _workspace.reset();
        if (_tourSync) {
            _tourSync->setOnListed({});
        }
        _appRoot.reset();
        _frame.reset();
    }
    Shell(Shell const&) = delete;
    Shell& operator=(Shell const&) = delete;
    Shell(Shell&&) = delete;
    Shell& operator=(Shell&&) = delete;

    /// Hands the session the source's connects and events. Registered once: they reach whichever session is
    /// current, and nothing once the shell is gone.
    void listen(Source& source) {
        if (_listening) {
            return;
        }
        _listening = true;
        _connections = source.connections();
        source.onConnected([this, &source, alive = std::weak_ptr<bool>{_alive}] {
            if (auto const live = alive.lock(); live != nullptr && *live && _session) {
                _session->reconnected();
            }
            // A turn runs on its connection: it ends with that, and not with a handshake accepted late.
            bool const replaced = _connections != source.connections();
            _connections = source.connections();
            if (auto const live = alive.lock(); live != nullptr && *live && _chat && replaced) {
                _chat->reconnected();
            }
            if (auto const live = alive.lock(); live != nullptr && *live && _customSync) {
                _customSync->reconnected();
            }
            if (auto const live = alive.lock(); live != nullptr && *live && _tourSync) {
                _tourSync->reconnected();
            }
        });
        source.onEvent([this, alive = std::weak_ptr<bool>{_alive}](wire::EventBody const& event) {
            if (auto const live = alive.lock(); live != nullptr && *live && _session) {
                _session->deliverEvent(event);
            }
            if (auto const live = alive.lock(); live != nullptr && *live && _chat) {
                _chat->deliverEvent(event);
            }
            if (auto const live = alive.lock(); live != nullptr && *live && _customSync) {
                _customSync->deliverEvent(event);
            }
            if (auto const live = alive.lock(); live != nullptr && *live && _tourSync) {
                _tourSync->deliverEvent(event);
            }
        });
    }

    /// Loads the bundle's screens and mounts the start screen.
    // NOLINTNEXTLINE(readability-function-cognitive-complexity): one step per part of the session the shell wires.
    void start(ui::Bundle const& bundle, Source& source) {
        _source = &source;
        loadDocuments(bundle);
        std::string const start = _options.startScreen.empty() ? firstScreen(false) : _options.startScreen;
        if (start.empty()) {
            show("The application has no screen this client can open.");
            return;
        }
        ui::SessionOptions sessionOptions;
        sessionOptions.scheduler = &_context->scheduler();
        sessionOptions.catalog = source.catalog();
        sessionOptions.developmentTools = _options.dev ? ui::DevelopmentTools::On : ui::DevelopmentTools::Off;
        sessionOptions.watcher = source.watcher();
        _session = std::make_unique<ui::Session>(_context->runtime(), std::move(sessionOptions));
        installCatalogues();
        applyLocale(_options.locale.empty() ? std::string{"en"} : _options.locale);
        _chatHost.connect(*_session);
        followWidthClass();
        followConnection(source);
        listen(source);
        // Made before the first frame, which lists the runtime tours; it goes through the screens' own dispatcher.
        _tourSync = std::make_unique<ui::TourSync>(source.dispatcher(), _session.get());
        _tourSync->setOnListed([this](std::vector<ui::TourDecl> const& listed) {
            if (_appRoot != nullptr) {
                _appRoot->setRuntimeTours(listed);
            }
        });
        showPermitted();
        // Through the screens' own dispatcher, so its calls carry their session and go where their models go; the
        // session carries its watch.
        _customSync = std::make_unique<ui::CustomScreenSync>(
            source.dispatcher(), source.bundle() != nullptr ? source.bundle()->applicationId : std::string{},
            [this] { return _source->catalog(); }, _session.get());
        ui::DocumentScreenHostOptions hostOptions;
        hostOptions.documents = [this](std::string_view screenId) -> std::shared_ptr<ui::Document const> {
            if (ui::isCustomScreenId(screenId)) {
                return _customSync->documents().find(screenId);
            }
            if (ui::reservedClientId(screenId) != nullptr) {
                // Only the client's own documents (the chat panel, the tour card), whatever the server listed.
                auto const panel = _generated.find(screenId);
                return panel == _generated.end() ? nullptr : panel->second;
            }
            auto const found = _documents.find(screenId);
            if (found != _documents.end()) {
                return found->second;
            }
            // The explorer's "Try it" documents.
            auto const generated = _generated.find(screenId);
            return generated == _generated.end() ? nullptr : generated->second;
        };
        hostOptions.backend = _backend;
        // A draft asks before its tab closes, as unsaved edits do; every other dirty screen keeps this client's rule
        // of staying open.
        hostOptions.guard = [this](ui::ScreenHandle& screen, std::function<void(ui::CloseChoice)> const& choose) {
            if (!ui::DocumentScreenHost::drafted(screen) || _frame == nullptr) {
                choose(ui::CloseChoice::Cancel);
                return;
            }
            _frame->confirm(
                "Discard the draft of " + screen.title().peek() + "?", "Discard", "Keep",
                [choose](bool discard) { choose(discard ? ui::CloseChoice::Discard : ui::CloseChoice::Cancel); });
        };
        _application = std::make_unique<ApplicationHost>(
            source, _options.signIn, _options.downloads,
            [this](SignedIn signedIn) {
                reloadThen(true, [this, signedIn = std::move(signedIn)](auto done) mutable {
                    // What the chat showed belongs to the session being replaced.
                    if (_chat) {
                        _chat->handOver();
                    }
                    _source->signIn(std::move(signedIn.principal), std::move(signedIn.token), std::move(done));
                });
            },
            [this] { signOut(); }, [this](std::string const& text) { problem(text); });
        _application->setBrowserFiles(_options.browserFiles);
        source.setAsker(
            [this](model::Question const& question, model::Answer const& answer) { ask(question, answer); });
        _application->setBrowserSaver(_options.browserSaver);
        _application->setPermissionsSink([this, alive = std::weak_ptr<bool>{_alive}] {
            _source->refreshPermitted([this, alive] {
                if (auto const live = alive.lock(); live != nullptr && *live) {
                    showPermitted();
                }
            });
        });
        _application->setLocaleSink([this, alive = std::weak_ptr<bool>{_alive}](std::string const& locale) {
            auto const live = alive.lock();
            if (live == nullptr || !*live) {
                return;
            }
            reportMissingFacts(locale);
            followLocale(locale);
            relabel();
            if (_options.onLocale) {
                _options.onLocale(locale);
            }
        });
        hostOptions.application = _application.get();
        hostOptions.diagnostics = [this](ui::Refusal const& refusal) { problem(refusal.message()); };
        _host = std::make_unique<Host>(
            *_session, source.dispatcher(), std::move(hostOptions),
            [this](ui::NavigateRequest request) { navigate(std::move(request)); },
            [this](ui::ScreenHandle& screen) {
                if (_workspace) {
                    _workspace->screenClosed(screen);
                }
            });
        _customChrome = std::make_unique<ui::CustomScreenChrome>(customChromeOptions());
        _customSync->setOnListed(
            [this](ui::CustomScreensListed const& listed, std::vector<std::string> const& /*dropped*/) {
                _customChrome->listed(listed);
            });
        _hosts.add(std::string{kExplorer}, [this](ui::ParamMap const& params, ui::ContainerWidget& page) {
            static_cast<void>(params);
            return std::expected<std::unique_ptr<ui::ScreenHandle>, ui::MountError>{openExplorer(page)};
        });
        if (_options.history != nullptr) {
            _routes.emplace(*_options.history, [this](std::string const& route) { openRoute(route); });
            // A start screen asked for by name wins over the route the history holds.
            if (_options.startScreen.empty()) {
                _wanted = _routes->initial();
            }
        }
        // A start screen that is not public is used by the principal the source opened with, so the frame shows its
        // chrome from the start.
        _signedIn = !_source->isPublic(start);
        buildFrame();
        if (!openWanted()) {
            mount(start, _options.startParams);
        }
        if (_options.dev) {
            _poll = _context->scheduler().every(kDevPollEvery, [this, alive = std::weak_ptr<bool>{_alive}] {
                _source->poll([this, alive](std::vector<std::string> const& changed) {
                    if (auto const live = alive.lock(); live != nullptr && *live) {
                        reloadChanged(changed);
                    }
                });
            });
        }
    }

    /// Reads the source's catalogues and the server's texts, reports each that did not load, and gives the session a
    /// provider over both, the server's texts first since the server owns them, so every `t` re-resolves. Called each
    /// time a bundle is loaded and each time the server's texts change.
    void installCatalogues() {
        _catalogues = _source->catalogues();
        // Each line once per shell: a development poll installs them every second.
        auto const report = [this](std::vector<std::string> const& lines) {
            for (std::string const& line : lines) {
                if (_reportedCatalogueProblems.insert(line).second) {
                    problem(line);
                }
            }
        };
        report(_catalogues.problems());
        report(_source->texts().problems());
        _session->setTranslations(ui::layeredProvider(_source->texts(), _catalogues));
    }

    /// Makes @p locale the session's: its catalogue, and its number, money and date facts from the locale table.
    void applyLocale(std::string const& locale) {
        _session->setLocale(locale);
        reportMissingFacts(locale);
        followLocale(locale);
    }

    /// Hands @p locale to the source, which carries it on every request and asks the server for its texts in it; the
    /// texts that arrive are installed beside the catalogues.
    void followLocale(std::string const& locale) {
        _source->setLocale(locale, [this, alive = std::weak_ptr<bool>{_alive}] {
            if (auto const live = alive.lock(); live != nullptr && *live && _session) {
                installCatalogues();
                // What the frame wrote itself, not through `t`, is written again in the texts that came.
                relabel();
            }
        });
    }

    /// Reports a locale the table has no facts for, once per tag: its numbers, money and dates are written as `en`'s.
    void reportMissingFacts(std::string const& locale) {
        if (ui::findLocaleFacts(locale) == nullptr && _missingFacts.insert(locale).second) {
            problem("no formatting facts for locale `" + locale + "`; numbers, money and dates use en's");
        }
    }

    /// The session's locale, which the navigator reads when it draws a title or a heading.
    [[nodiscard]] std::string currentLocale() const {
        return _session ? _session->formattingNow().locale : std::string{"en"};
    }

    /// Draws the navigator's titles and headings again in the session's locale, and the top bar's caption.
    void relabel() {
        if (_frame) {
            _frame->navigator().relabel();
        }
        showActiveTitle();
        showToursMenu();
        if (_customChrome) {
            _customChrome->controller().titlesChanged();
        }
    }

    /// Writes the client's platform, its source's backend name and its connection state into the session before the
    /// first mount, then each change of the connection state, so `{"env": "platform"}`, `{"env": "backend"}` and
    /// `{"env": "online"}` read what the client is. Registered once, like the source's other listeners.
    void followConnection(Source& source) {
        _session->setEnvironmentValue("platform", ui::Value{std::string{platformName()}});
        _session->setEnvironmentValue("backend", ui::Value{source.backendName()});
        _session->setEnvironmentValue("online", ui::Value{source.online()});
        showConnection(source.online());
        if (_followingConnection) {
            return;
        }
        _followingConnection = true;
        source.onOnline([this, alive = std::weak_ptr<bool>{_alive}](bool online) {
            if (auto const live = alive.lock(); live != nullptr && *live && _session) {
                _session->setEnvironmentValue("online", ui::Value{online});
                showConnection(online);
            }
        });
    }

    /// Takes the connection state the sidebar's foot draws from the transport: connected while it is up, reconnecting
    /// from the moment it drops (every transport retries by itself), and offline once it has stayed down for
    /// `kOfflineAfter`.
    void showConnection(bool online) {
        _offlineTimer.cancel();
        _connection = online ? ui::ConnectionState::Connected : ui::ConnectionState::Reconnecting;
        if (!online) {
            _offlineTimer =
                _context->scheduler().after(ui::kOfflineAfter, [this, alive = std::weak_ptr<bool>{_alive}] {
                    if (auto const live = alive.lock(); live != nullptr && *live) {
                        _connection = ui::ConnectionState::Offline;
                        passConnection();
                    }
                });
        }
        passConnection();
    }

    /// Hands the connection state to the declared parts, which draw it, when there are any.
    void passConnection() {
        if (_parts) {
            _parts->setConnection(_connection);
        }
    }

    /// Writes the backend's width class into the session before the first mount, then each change of it, so every
    /// `{"env": "widthClass"}` in every tab follows the window.
    void followWidthClass() {
        auto const writeSurface = [this] {
            _session->setEnvironmentValue("heightClass", ui::Value{_backend->heightClass()});
            _session->setEnvironmentValue("pointer", ui::Value{_backend->pointer()});
        };
        writeSurface();
        _backend->setOnSurface([this, writeSurface, alive = std::weak_ptr<bool>{_alive}] {
            if (auto const live = alive.lock(); live != nullptr && *live && _session) {
                writeSurface();
            }
        });
        _session->setEnvironmentValue("widthClass", ui::Value{_backend->widthClass()});
        _backend->setOnWidthClass([this, alive = std::weak_ptr<bool>{_alive}](std::string const& widthClass) {
            if (auto const live = alive.lock(); live != nullptr && *live && _session) {
                _session->setEnvironmentValue("widthClass", ui::Value{widthClass});
                if (_workspace) {
                    _workspace->setWidthClass(widthClass);
                }
                if (_frame) {
                    _frame->setCompact(compactFrame(widthClass));
                    if (_tours) {
                        _tours->formChanged();
                    }
                    if (_chatBinding) {
                        _chatBinding->refresh();
                    }
                }
            }
        });
    }

    void inspectFocused(std::function<void(ui::Inspector&)> const& visit) override {
        ui::ScreenHandle* const shown = _workspace ? _workspace->activeHandle() : nullptr;
        if (shown == nullptr || !visit) {
            return;
        }
        if (std::optional<ui::Inspector> inspector = ui::DocumentScreenHost::inspector(*shown)) {
            visit(*inspector);
        }
    }

    std::expected<void, std::string> startTour(std::string_view tourId) override {
        if (_tours == nullptr) {
            return std::unexpected("no tour can start: the shell shows no frame with an app document, so `" +
                                   std::string{tourId} + "` does not run");
        }
        auto const started = _tours->start(tourId);
        if (!started) {
            return std::unexpected(started.error().message());
        }
        return {};
    }

    /// Shows @p text in place of any screen, and reports it.
    void show(std::string const& text) {
        problem(text);
        unmount();
        _message.emplace(_context->runtime(), *_backend,
                         ui::text(ui::Text{.text = text, .role = ui::TextRole::Error}));
    }

private:
    // The explorer over what the source holds now: the catalog, every model's schemas, and the loaded documents.
    std::unique_ptr<ui::ScreenHandle> openExplorer(ui::ContainerWidget& page) {
        ui::ExplorerOptions explorer;
        if (ui::CatalogReply const* const catalog = _source->catalogReply()) {
            explorer.catalog = *catalog;
        }
        explorer.facts = _source->catalog();
        explorer.schemas = _source->schemasByModel();
        explorer.documents = _documents;
        if (_appDocument) {
            explorer.documents.emplace(std::string{ui::kAppFile}, _appDocument);
        }
        explorer.host = _host.get();
        explorer.provide = [this](std::string const& screenId, std::shared_ptr<ui::Document const> document) {
            _generated.insert_or_assign(screenId, std::move(document));
        };
        explorer.onOpen = [this](std::string const& screenId) {
            // Posted: the button that asked is a widget of the explorer's tab.
            _context->executor().post([this, alive = std::weak_ptr<bool>{_alive}, screenId] {
                if (auto const live = alive.lock(); live != nullptr && *live) {
                    mountFromFrame(screenId, {});
                }
            });
        };
        return std::make_unique<ui::Explorer>(_context->runtime(), *_backend, page, std::move(explorer));
    }

    // What `{"can": …}` reads: the actions the current catalog lets the principal run.
    void showPermitted() {
        ui::CatalogReply const* const catalog = _source->catalogReply();
        if (_session == nullptr || catalog == nullptr) {
            return;
        }
        _session->setPermitted(
            std::set<std::string, std::less<>>{catalog->permitted.begin(), catalog->permitted.end()});
    }

    // Signing out, from the frame's button or a document's `signOut`: every screen goes first, so their private
    // instances are released under the session that owns them; from a posted task, since the screen that signed out
    // may still be running its commands.
    void signOut() {
        if (std::exchange(_signingOut, true)) {
            return;
        }
        // Ends the chat first: the request carries the session it was sent under, which proves who is asking, since
        // the server cannot see a sign-out. It is ended whatever the last probe said, since a refused probe leaves the
        // conversations in this client. Its answer is not waited for: without a connection it may never come, and
        // what the document does next belongs to the session after this one.
        if (_chat) {
            _chat->end({});
        }
        reloadThen(false, [this](auto done) {
            _context->executor().post([this, alive = std::weak_ptr<bool>{_alive}, done = std::move(done)] {
                if (auto const live = alive.lock(); live != nullptr && *live) {
                    resetTours();
                    // A failed reload keeps the frame, so its Tours menu goes now.
                    showToursMenu();
                    unmount();
                    // After the screens that read it, and before the session changes hands; its counts go first.
                    resetParts();
                    _badges.reset();
                    _appRoot.reset();
                    // What the screens fetched since the sign-out began is the old session's too.
                    _session->clear();
                    _source->signOut(done);
                }
            });
        });
    }

    // Asks the person what an action asks, in the frame's dialog: a button for each answer, and one that gives none.
    void ask(model::Question const& question, model::Answer const& answer) {
        if (_frame == nullptr || _session == nullptr) {
            answer(std::nullopt);
            return;
        }
        ui::FormatContext const format = _session->formattingNow();
        std::vector<ui::ShellFrame::Choice> choices;
        choices.reserve(question.answers.size() + 1);
        for (std::string const& each : question.answers) {
            choices.push_back(
                {.label = ui::answerText(question, each, format),
                 .testId = "shell_confirm_" + each,
                 .emphasis = each == question.suggested ? ui::ButtonEmphasis::Primary : ui::ButtonEmphasis::Normal});
        }
        choices.push_back(
            {.label = ui::shellText("morph.shell.contextCancel", format), .testId = "shell_confirm_cancel"});
        _frame->choose(
            ui::questionText(question, format), std::move(choices),
            [answer, answers = question.answers](std::optional<std::size_t> choice) {
                answer(choice && *choice < answers.size() ? std::optional{answers.at(*choice)} : std::nullopt);
            });
    }

    // The frame and its workspace for the catalog the source holds now: the navigator lists its entries, so a new
    // session's catalog gets a new frame. Every tab of the old one is closed.
    // NOLINTNEXTLINE(readability-function-cognitive-complexity): one step per part of the frame the shell builds.
    void buildFrame() {
        // A new frame is a new session's: what the old one learnt about custom screens is forgotten.
        if (_customChrome) {
            _customChrome->attach(nullptr);
            (*_customSync).reset();
            // The fetch of a route the old session asked for is dropped with the sync's replies.
            _fetchingRoute = false;
            _customChrome->setOffered(false);
        }
        resetHead();
        resetParts();
        _badges.reset();
        _chatPanel.reset();
        resetTours();
        _workspace.reset();
        _appRoot.reset();
        if (_frame != nullptr) {
            // A question of the old session's call has no one left to answer it.
            _frame->dismissQuestions();
        }
        _frame.reset();
        // No frame, no panel in view: a recording stops before the new frame is built.
        if (_chatBinding) {
            _chatBinding->refresh();
        }
        ui::CatalogReply const* const catalog = _source->catalogReply();
        std::vector<ui::CatalogEntry> entries;
        if (catalog != nullptr) {
            for (ui::CatalogEntry const& entry : catalog->entries) {
                // The navigator lists what a signed-in person opens; before sign-in the public screens are opened by
                // the shell itself.
                if (_documents.contains(entry.id) && !entry.isPublic) {
                    entries.push_back(entry);
                }
            }
        }
        // The explorer, once there is a navigator to list it in.
        if (!entries.empty()) {
            entries.push_back(ui::CatalogEntry{.id = std::string{kExplorer},
                                               .title = "Explorer",
                                               .module = "Tools",
                                               .singleton = true,
                                               .host = std::string{kExplorer}});
        }
        ui::ShellFrameOptions frame;
        frame.applicationName = _source->bundle() != nullptr ? _source->bundle()->applicationId : std::string{};
        frame.navigator.entries = entries;
        frame.navigator.titles = [this](ui::CatalogEntry const& entry) {
            return ui::catalogTitlesIn(entry, &_catalogues, currentLocale());
        };
        frame.navigator.label = [this](std::string_view text) {
            return ui::catalogLabel(_catalogues, text, currentLocale());
        };
        frame.navigator.onOpen = [this](std::string const& screenId) {
            // Posted: the navigator's button is a widget of the frame, which a mount may rebuild.
            _context->executor().post([this, alive = std::weak_ptr<bool>{_alive}, screenId] {
                if (auto const live = alive.lock(); live != nullptr && *live && !_reloading) {
                    if (ui::isCustomScreenId(screenId) && _customChrome) {
                        _customChrome->openCustom(screenId, {});
                    } else {
                        mount(screenId, {});
                    }
                }
            });
        };
        // The same sign-out as a document's `signOut`: the session's cache goes, and the host releases the browser's
        // files before it calls the shell's own sign-out.
        frame.onSignOut = [this] {
            _session->clear();
            _application->signOut();
        };
        frame.compact = compactFrame(_backend->widthClass());
        _frame = std::make_unique<ui::ShellFrame>(*_backend, nullptr, std::move(frame));
        _frame->setCompact(compactFrame(_backend->widthClass()));
        // Re-wired on every rebuild, since _frame is replaced here but _application is not: the sink must
        // dereference _frame at call time, never capture it directly, so it keeps working across a rebuild.
        _application->setNotifySink([this](std::string const& text, std::string const& role) {
            if (_frame == nullptr) {
                return false;
            }
            _frame->showToast(text, roleToTone(role));
            return true;
        });
        // Whether a sign-in happened is the shell's own fact: a local source's signed-out principal is its `--user`
        // name, and its signed-out catalog lists the screens, so neither tells signed in from signed out.
        showSignedIn();
        ui::WorkspaceOptions tabs;
        tabs.screens = [entries = catalog != nullptr ? catalog->entries
                                                     : std::vector<ui::CatalogEntry>{}](std::string_view screenId) {
            if (screenId == kExplorer) {
                return ui::WorkspaceScreen{.singleton = true, .host = std::string{kExplorer}};
            }
            for (ui::CatalogEntry const& entry : entries) {
                if (entry.id == screenId) {
                    return ui::WorkspaceScreen{.singleton = entry.singleton,
                                               .reuseEmpty = entry.reuseEmpty,
                                               .host = entry.host.value_or(std::string{}),
                                               .available = entry.available};
                }
            }
            return ui::WorkspaceScreen{};
        };
        tabs.onChanged = [this] {
            showActiveTitle();
            followChat();
            followTours();
        };
        tabs.diagnostics = [this](ui::Refusal const& refusal) { problem(refusal.message()); };
        tabs.hosts = &_hosts;
        // The shell mounts the head row itself, in its top bar: an in-page head would show it a second time. An
        // application that declares the search, the inbox or the person's menu has the top bar for them, and its
        // screens keep their heads in the page; so does one that declares any tour.
        tabs.chrome = [this](ui::WorkspaceTabId tab, std::string_view screenId) -> ui::Node {
            return _customChrome ? _customChrome->chromeFor(tab, screenId) : nullptr;
        };
        bool const declaredBar = _appDocument && _appDocument->shell &&
                                 (!_appDocument->shell->search.empty() || _appDocument->shell->inbox ||
                                  _appDocument->shell->principal || _appDocument->shell->help);
        _headInPage = declaredBar || (_appDocument && !_appDocument->tours.empty());
        ++_workspaceNumber;
        _workspace = std::make_unique<ui::Workspace>(
            _context->runtime(), *_backend, *_host, std::move(tabs), &_frame->page(),
            _headInPage ? ui::HeadPlacement::InPageTitled : ui::HeadPlacement::External);
        if (_customChrome) {
            _customChrome->attach(&_workspace->model());
            probeCustomScreens();
        }
        mountApp();
        followBadges();
        followParts();
        buildChat();
        buildTours();
        // A new frame is a new session's: its runtime tours are listed again, into the new app root.
        if (_tourSync) {
            (*_tourSync).reset();
            _tourSync->list();
        }
    }

    // Asks the server whether it offers custom screens, for the session the frame was built for.
    void probeCustomScreens() {
        _customSync->probe([this, alive = std::weak_ptr<bool>{_alive}](bool offered) {
            if (auto const live = alive.lock(); live != nullptr && *live && _customChrome) {
                _customChrome->setOffered(offered);
            }
        });
    }

    // What the custom screens chrome works with: the host, the bundle's documents and catalog, the navigator's
    // titles, this shell's way of opening a tab, and its toast.
    // NOLINTNEXTLINE(readability-function-cognitive-complexity): builds the chrome's options, one small handler each
    ui::CustomScreenChromeOptions customChromeOptions() {
        ui::CustomScreenChromeOptions options;
        options.runtime = &_context->runtime();
        options.backend = _backend;
        options.host = _host.get();
        options.sync = _customSync.get();
        options.documents = [this](std::string_view screenId) -> std::shared_ptr<ui::Document const> {
            auto const found = _documents.find(screenId);
            return found == _documents.end() ? nullptr : found->second;
        };
        options.sourceOf = [this](std::string_view screenId) -> std::string {
            ui::Bundle const* const bundle = _source->bundle();
            if (bundle == nullptr) {
                return {};
            }
            auto const found = bundle->documents.find(screenId);
            return found == bundle->documents.end() ? std::string{} : found->second;
        };
        options.catalog = [this] { return _source->catalog(); };
        options.titleOf = [this](std::string_view screenId) -> std::string {
            if (ui::CatalogReply const* const catalog = _source->catalogReply()) {
                auto const entry = std::ranges::find(catalog->entries, screenId, &ui::CatalogEntry::id);
                if (entry != catalog->entries.end()) {
                    std::vector<std::string> const titles = ui::catalogTitlesIn(*entry, &_catalogues, currentLocale());
                    if (!titles.empty()) {
                        return titles.front();
                    }
                }
            }
            return std::string{screenId};
        };
        options.openTab = [this](std::string const& screenId,
                                 ui::ParamMap const& params) -> std::expected<void, std::string> {
            auto const mounted = tryMount(screenId, params);
            if (!mounted) {
                return std::unexpected(mounted.error());
            }
            return {};
        };
        options.notify = [this](std::string const& text, ui::Tone tone) {
            if (_frame != nullptr) {
                _frame->showToast(text, tone);
            }
        };
        options.navigations = [this] { return _navigations; };
        // A screen that took a tab's place is what the address names now, as one a navigation opened is.
        options.onOpenedInPlace = [this](ui::WorkspaceTabId tab) {
            ++_navigations;
            if (_workspace == nullptr || _workspace->model().active().peek() != tab) {
                return;
            }
            ui::ScreenHandle const* const handle = _workspace->model().handleOf(tab);
            std::optional<std::string> const screen =
                handle == nullptr ? std::nullopt : ui::DocumentScreenHost::screenIdOf(*handle);
            if (screen) {
                showRoute(*screen, activeParams().value_or(ui::ParamMap{}));
            }
        };
        options.onListChanged = [this] {
            if (_frame != nullptr && _customChrome != nullptr) {
                _frame->navigator().setCustom(_customChrome->navigatorEntries(), _customChrome->navigatorNote());
            }
        };
        return options;
    }

    // The chat's panel in the new frame, shown once the server says it offers one. A document, mounted as any screen
    // is. The client outlives frames, since a sign-in rebuilds the frame and what it was showing is the session's.
    void buildChat() {
        if (!_chat) {
            _chat = std::make_unique<ui::chat::ChatClient>(
                _source->exchange(), [this] { return _source->currentSession(); }, [this] { chatChanged(); });
            _chat->onUndelivered([this] {
                return ui::detail::shownInternalFailure(std::string{ui::kUndelivered}, _session->formatting());
            });
            _chat->onConnection([this] { return _source->connections(); });
            _chat->onDraft(
                [this](ui::chat::ChatClient::DraftProposal const& proposal) { mountProposedDraft(proposal); });
            _chat->onModels([this](std::uint64_t origin) { return contextOfOrigin(origin); });
            if (_options.dictation) {
                _recorder = _options.dictation();
            }
            _chatBinding = std::make_unique<ui::chat::ChatPanelBinding>(
                _chatHost, *_chat, [this] { return chatContext(); }, [this] { return chatOrigin(); },
                [this] { return chatDraft(); }, _recorder.get(),
                [this] { return _frame != nullptr && _frame->chatVisible(); });
        }
        auto document = ui::chat::chatPanelDocument();
        if (!document) {
            problem("the chat panel: " + document.error().message());
            return;
        }
        _generated.insert_or_assign(std::string{ui::chat::kChatPanelId}, std::move(*document));
        auto mounted = _host->mountInto(ui::chat::kChatPanelId, {}, _frame->chatSlot());
        if (!mounted) {
            problem("the chat panel: " + mounted.error().reason);
            return;
        }
        _chatPanel = std::move(*mounted);
        _chat->probe();
        chatChanged();
    }

    // Where the person is, for a chat turn; nothing while a screen with no document behind it is active.
    [[nodiscard]] std::optional<ui::chat::TurnRequest> chatContext() const {
        ui::ScreenHandle* const shown = _workspace ? _workspace->activeHandle() : nullptr;
        return shown == nullptr ? std::nullopt : ui::DocumentScreenHost::chatContext(*shown);
    }

    // Names the active tab for a turn: the workspace it belongs to in the high half, since tab ids restart with each
    // workspace, and the tab in the low half. 0 is no tab.
    [[nodiscard]] std::uint64_t chatOrigin() const {
        std::optional<ui::WorkspaceTabId> const tab = _workspace ? _workspace->model().active().peek() : std::nullopt;
        return tab ? (_workspaceNumber << 32U) | (tab->value & 0xFFFFFFFFU) : std::uint64_t{0};
    }

    // The draft the active tab holds, for a turn's context; nothing for no draft, or one the server would refuse as
    // over its bound, which the conversation then says.
    [[nodiscard]] std::optional<std::string> chatDraft() {
        std::optional<ui::WorkspaceTabId> const tab = _workspace ? _workspace->model().active().peek() : std::nullopt;
        std::optional<std::string> draft = tab && _customChrome ? _customChrome->draftOf(*tab) : std::nullopt;
        if (draft && draft->size() > _chat->maxDraftBytes()) {
            _chat->note(
                "The draft on this screen is too long to send, so the assistant sees the screen as it is saved.");
            return std::nullopt;
        }
        return draft;
    }

    // The tab a `chatOrigin` names, whose workspace is the caller's to check.
    [[nodiscard]] static ui::WorkspaceTabId tabOfOrigin(std::uint64_t origin) {
        return ui::WorkspaceTabId{origin & 0xFFFFFFFFU};
    }

    // Where the tab a turn was started in is now; nothing once it is closed, or for a tab of an earlier workspace.
    [[nodiscard]] std::optional<ui::chat::TurnRequest> contextOfOrigin(std::uint64_t origin) const {
        if (!_workspace || origin == 0 || (origin >> 32U) != _workspaceNumber) {
            return std::nullopt;
        }
        ui::ScreenHandle* const handle = _workspace->model().handleOf(tabOfOrigin(origin));
        return handle == nullptr ? std::nullopt : ui::DocumentScreenHost::chatContext(*handle);
    }

    // A draft the assistant proposed goes to the chrome, which mounts it as the draft of the tab the turn started in,
    // and only while that tab is still open and shows the screen the turn was about. A turn started before the
    // workspace was rebuilt (a sign-in) names a tab that no longer exists, whatever its number.
    void mountProposedDraft(ui::chat::ChatClient::DraftProposal const& proposal) {
        std::optional<ui::chat::TurnRequest> const context = contextOfOrigin(proposal.origin);
        if (!_customChrome || !context || context->screenId != proposal.screenId ||
            context->identity != proposal.identity) {
            return;
        }
        static_cast<void>(
            _customChrome->proposeDraft(tabOfOrigin(proposal.origin), proposal.screenId, proposal.document));
    }

    // The panel shows the active tab's conversation.
    void followChat() {
        if (!_chat) {
            return;
        }
        auto const context = chatContext();
        _chat->selectConversation(context ? context->screenId : std::string{},
                                  context ? context->identity : std::string{});
        if (_chatBinding) {
            _chatBinding->refresh();
        }
    }

    void chatChanged() {
        if (_frame) {
            _frame->setChatShown(_chat->available());
        }
        if (_chatBinding) {
            _chatBinding->refresh();
        }
    }

    // What a tour reaches of this shell: its workspace, its frame and its navigator.
    class Tours final : public ui::TourShell {
    public:
        explicit Tours(Shell& shell) : _shell{&shell} {}

        std::expected<void, ui::MountError> openScreen(std::string const& screenId,
                                                       ui::ParamMap const& params) override {
            auto const opened = _shell->tryMount(screenId, params);
            if (!opened) {
                return std::unexpected(ui::MountError{.screenId = screenId, .reason = opened.error(), .pointer = {}});
            }
            return {};
        }
        [[nodiscard]] bool shows(std::string const& screenId, ui::ParamMap const& params) const override {
            ui::ScreenHandle const* const handle = _shell->_workspace ? _shell->_workspace->activeHandle() : nullptr;
            if (handle == nullptr || _shell->activeBaseScreen() != screenId) {
                return false;
            }
            std::optional<std::string> const wanted = _shell->_host->identityOf(screenId, params);
            return !wanted || wanted == ui::identityKey(handle->identity().peek());
        }
        [[nodiscard]] std::string activeScreen() const override { return _shell->activeBaseScreen(); }
        [[nodiscard]] std::string screenTitle(std::string const& screenId) const override {
            return _shell->screenTitleOf(screenId);
        }
        [[nodiscard]] bool compact() const override { return _shell->_frame != nullptr && _shell->_frame->compact(); }
        void revealNavEntry(std::string const& screenId) override {
            if (_shell->_frame != nullptr) {
                static_cast<void>(_shell->_frame->navigator().reveal(screenId));
            }
        }
        ui::SpotlightWidget& spotlight() override { return _shell->tourSpotlight(); }
        // The card's widgets follow the host values in a flush posted when they change; a post made now runs after it.
        void afterCardUpdated(std::function<void()> then) override {
            _shell->_context->executor().post([alive = std::weak_ptr<bool>{_shell->_alive}, then = std::move(then)] {
                if (auto const live = alive.lock(); live != nullptr && *live) {
                    then();
                }
            });
        }
        void notify(std::string const& text, ui::Tone tone) override {
            if (_shell->_frame != nullptr) {
                _shell->_frame->showToast(text, tone);
            }
        }
        [[nodiscard]] std::string text(std::string_view key) const override {
            return ui::shellText(
                key, _shell->_session != nullptr ? _shell->_session->formattingNow() : ui::FormatContext{});
        }

    private:
        Shell* _shell;
    };

    // The screen the active tab shows, a custom screen named by the screen it is based on, as a tour compares it.
    [[nodiscard]] std::string activeBaseScreen() const {
        std::string screenId = activeScreen();
        if (ui::isCustomScreenId(screenId) && _customChrome != nullptr) {
            return _customChrome->controller().baseOf(screenId);
        }
        return screenId;
    }

    // The frame's spotlight, with the tour card mounted in it the first time a tour asks in this frame.
    ui::SpotlightWidget& tourSpotlight() {
        ui::SpotlightWidget& spotlight = _frame->spotlight();
        if (_tourCard == nullptr) {
            auto document = ui::tourCardDocument();
            if (!document) {
                problem("the tour card: " + document.error().message());
                return spotlight;
            }
            _generated.insert_or_assign(std::string{ui::kTourCardId}, std::move(*document));
            auto mounted = _host->mountInto(ui::kTourCardId, {}, spotlight);
            if (!mounted) {
                problem("the tour card: " + mounted.error().reason);
                return spotlight;
            }
            _tourCard = std::move(*mounted);
        }
        return spotlight;
    }

    // The frame's tours: the controller over this shell, the Tours menu following the app document's tours and the
    // active tab, and `tour.start` for every document. With no app root there is nothing to offer.
    void buildTours() {
        if (!_tourBinding) {
            _tourBinding = std::make_unique<ui::TourCardBinding>(
                _chatHost, [this] { return _tours.get(); },
                [this](std::function<void()> work) {
                    // Posted: a step can open a screen, and the command runs inside one of a widget's handlers.
                    _context->executor().post([alive = std::weak_ptr<bool>{_alive}, work = std::move(work)] {
                        if (auto const live = alive.lock(); live != nullptr && *live) {
                            work();
                        }
                    });
                },
                [this](std::string const& text) { problem(text); });
        }
        _frame->setOnTour([this](std::string const& tourId) {
            // Posted: the menu is a widget of the frame, and the tour may open a screen. The id is copied, since the
            // menu's entries are rebuilt while the tour starts.
            _context->executor().post([this, alive = std::weak_ptr<bool>{_alive}, chosen = std::string{tourId}] {
                if (auto const live = alive.lock(); live == nullptr || !*live) {
                    return;
                }
                if (!_tours) {
                    problem("the tour `" + chosen + "` cannot start: this window runs no tours");
                } else if (auto const started = _tours->start(chosen); !started) {
                    problem(started.error().message());
                }
            });
        });
        if (_appRoot == nullptr) {
            _frame->setTours(ui::ShellToursView{});
            return;
        }
        ui::TourControllerOptions options;
        options.warn = [this](std::string const& text) { problem(text); };
        options.onChanged = [this] {
            if (_tourBinding) {
                _tourBinding->refresh();
            }
        };
        _tours = std::make_unique<ui::TourController>(_context->runtime(), *_appRoot, _tourShell, std::move(options));
        _toursMenu = std::make_unique<reactive::Effect>(_context->runtime(), [this] {
            static_cast<void>(_appRoot->tours().get());
            _context->runtime().untracked([this] { showToursMenu(); });
        });
    }

    // The Tours menu follows the active tab, and a step waiting for the screen now active moves on.
    void followTours() {
        showToursMenu();
        if (_tours) {
            _tours->activeChanged();
        }
    }

    // The Tours menu for the active tab: its screen's tours under its title, then the general ones.
    void showToursMenu() {
        if (_frame == nullptr || _appRoot == nullptr || _session == nullptr) {
            return;
        }
        if (_tours == nullptr) {
            // No controller, so no choice could start a tour.
            _frame->setTours(ui::ShellToursView{});
            return;
        }
        std::string const screen = activeBaseScreen();
        ui::OfferedTours const offered = ui::offeredTours(_appRoot->tours().peek(), screen);
        ui::FormatContext const format = _session->formattingNow();
        ui::ShellToursView view;
        view.caption = ui::shellText("morph.shell.tours", format);
        view.name = ui::shellText("morph.shell.toursName", format);
        auto const group = [](std::string heading, std::vector<ui::Tour> const& tours) {
            ui::ShellTourGroup out{.heading = std::move(heading), .tours = {}};
            for (ui::Tour const& tour : tours) {
                out.tours.push_back(ui::ShellTourView{.id = tour.id, .title = tour.title, .summary = tour.summary});
            }
            return out;
        };
        if (!offered.screen.empty()) {
            view.groups.push_back(group(screenTitleOf(screen), offered.screen));
        }
        if (!offered.general.empty()) {
            view.groups.push_back(group(ui::shellText("morph.shell.toursGeneral", format), offered.general));
        }
        _frame->setTours(std::move(view));
        // The first tour the server adds brings the top bar, which has no place for a screen's head: the heads move
        // into the pages, where an application with tours of its own has them from the start.
        if (!_headInPage && _workspace && _frame->barParts()) {
            _headInPage = true;
            resetHead();
            _workspace->setHeadPlacement(ui::HeadPlacement::InPageTitled);
            showActiveHead();
        }
    }

    // Ends a running tour, then drops the frame's controller, its card and its menu: before the frame, the workspace
    // and the app root they read. The tour is ended here, not left to the frame's destruction, because a sign-out
    // whose reload fails keeps the frame: its spotlight would stay open over an emptied card, with nothing to close it
    // and the focus trapped inside. The controller's destructor stays inert since the spotlight belongs to the frame,
    // which may be gone by then. The card's values go back to their initial ones.
    void resetTours() {
        _toursMenu.reset();
        if (_tours) {
            _tours->end();
        }
        _tours.reset();
        _tourCard.reset();
        if (_tourBinding) {
            _tourBinding->refresh();
        }
    }

    // The frame is compact below `expanded`: with its sidebar, an 80-unit `medium` window would leave the page
    // narrower than any `compact` one, and without it the page is nearly the window.
    [[nodiscard]] static bool compactFrame(std::string_view widthClass) { return widthClass != "expanded"; }

    // Drops what follows the declared parts: before the root and the frame they read go.
    void resetParts() {
        _parts.reset();
        _deferred.reset();
        _contextReady = true;
    }

    // The declared parts of the app document, read from the app root and drawn by the frame. Made after the root and
    // the frame, and destroyed before either goes.
    void followParts() {
        if (_appRoot == nullptr || !_appDocument || !_appDocument->shell) {
            return;
        }
        ui::ShellBindingOptions options;
        options.model.moduleLabel = [this](std::string_view module) { return moduleLabelOf(module); };
        options.model.screenTitle = [this](std::string_view screenId) { return screenTitleOf(screenId); };
        options.model.screenListed = [this](std::string_view screenId) { return screenListedIn(screenId); };
        options.model.moduleListed = [this](std::string_view module) { return moduleListedIn(module); };
        options.model.replyIsRecord = [this](std::string_view action) { return replyIsRecord(action); };
        options.model.catalogueLocales = [this] { return _catalogues.locales(); };
        options.model.dirtyTabs = [this] { return _workspace ? _workspace->dirtyTabs() : std::size_t{0}; };
        options.model.closeDirtyTabs = [this] {
            if (_workspace) {
                _workspace->closeDirtyTabs();
            }
        };
        options.model.onProblem = [this](std::string const& text) { problem(text); };
        options.open = [this](ui::ShellPartsModel::Target const& target) { openTarget(target); };
        options.openAll = [this](std::vector<ui::ShellPartsModel::Target> const& targets) { openTargets(targets); };
        options.localeChosen = [this] { localeChosen(); };
        options.contextReady = [this, alive = std::weak_ptr<bool>{_alive}](bool ready) { contextReady(ready, alive); };
        _contextReady = !_appDocument->shell->context.has_value();
        _parts = std::make_unique<ui::ShellPartsBinding>(*_session, *_appRoot, *_appDocument->shell, *_frame,
                                                         std::move(options));
        passConnection();
    }

    // The switcher answered, failed or is not declared: the screen that waited mounts.
    void contextReady(bool ready, std::weak_ptr<bool> const& alive) {
        _contextReady = ready;
        if (!ready || !_deferred) {
            return;
        }
        _context->executor().post([this, alive] {
            auto const live = alive.lock();
            if (live == nullptr || !*live || !_deferred || !_contextReady) {
                return;
            }
            auto wanted = std::exchange(_deferred, std::nullopt);
            _message.reset();
            mount(wanted->first, wanted->second);
        });
    }

    // Opens a screen a hit or the inbox names, as a navigator choice does.
    void openTarget(ui::ShellPartsModel::Target const& target) {
        _context->executor().post([this, alive = std::weak_ptr<bool>{_alive}, target] {
            if (auto const live = alive.lock(); live != nullptr && *live) {
                mountFromFrame(target.screen, target.params);
            }
        });
    }

    // Opens several screens as tabs in order and leaves the first the active tab: it is activated again once the rest
    // are open, since each opening makes its own tab the active one.
    void openTargets(std::vector<ui::ShellPartsModel::Target> const& targets) {
        _context->executor().post([this, alive = std::weak_ptr<bool>{_alive}, targets] {
            auto const live = alive.lock();
            if (live == nullptr || !*live || _reloading) {
                return;
            }
            // The first hit that opened: a refused one leaves the tab before it active.
            std::optional<std::size_t> first;
            for (ui::ShellPartsModel::Target const& target : targets) {
                bool const opened = mountOrTell(target.screen, target.params).has_value();
                if (!first && opened && _workspace) {
                    first = _workspace->active();
                }
            }
            if (first && _workspace) {
                _workspace->activate(*first);
            }
        });
    }

    [[nodiscard]] bool screenListedIn(std::string_view screenId) const {
        ui::CatalogReply const* const catalog = _source == nullptr ? nullptr : _source->catalogReply();
        return catalog == nullptr || std::ranges::any_of(catalog->entries, [screenId](ui::CatalogEntry const& entry) {
                   return entry.id == screenId;
               });
    }

    [[nodiscard]] bool moduleListedIn(std::string_view module) const {
        ui::CatalogReply const* const catalog = _source == nullptr ? nullptr : _source->catalogReply();
        return catalog == nullptr || std::ranges::any_of(catalog->entries, [module](ui::CatalogEntry const& entry) {
                   return entry.module == module;
               });
    }

    // Whether the catalog says an action's reply holds a registered record; an action it does not know is taken to.
    [[nodiscard]] bool replyIsRecord(std::string_view action) const {
        if (_source == nullptr) {
            return true;
        }
        ui::Catalog const catalog = _source->catalog();
        auto const info = catalog.action ? catalog.action(action) : std::nullopt;
        return !info || !info->records.empty();
    }

    // The person's menu changed the language: the same steps a document's `setLocale` takes.
    void localeChosen() {
        std::string const locale = currentLocale();
        reportMissingFacts(locale);
        followLocale(locale);
        relabel();
        if (_options.onLocale) {
            _options.onLocale(locale);
        }
    }

    [[nodiscard]] std::string moduleLabelOf(std::string_view module) const {
        ui::CatalogReply const* const catalog = _source == nullptr ? nullptr : _source->catalogReply();
        if (catalog != nullptr) {
            for (ui::CatalogEntry const& entry : catalog->entries) {
                if (entry.module == module) {
                    return ui::catalogLabel(_catalogues, entry.group.empty() ? entry.module : entry.group,
                                            currentLocale());
                }
            }
        }
        return std::string{module};
    }

    [[nodiscard]] std::string screenTitleOf(std::string_view screenId) const {
        ui::CatalogReply const* const catalog = _source == nullptr ? nullptr : _source->catalogReply();
        if (catalog != nullptr) {
            for (ui::CatalogEntry const& entry : catalog->entries) {
                if (entry.id == screenId) {
                    auto const titles = ui::catalogTitlesIn(entry, &_catalogues, currentLocale());
                    return titles.empty() ? std::string{screenId} : titles.front();
                }
            }
        }
        return std::string{screenId};
    }

    // The app document's navigation counts, copied onto the navigator's entries as they change: made after the root
    // and the frame, and destroyed before either goes. A count for a screen the navigator does not list is reported
    // once.
    void followBadges() {
        if (_appRoot == nullptr) {
            return;
        }
        _badged.clear();
        _badges = std::make_unique<reactive::Effect>(_context->runtime(), [this] {
            std::vector<ui::NavigationBadge> const badges = _appRoot->navigationBadges().get();
            _context->runtime().untracked([this, &badges] { showBadges(badges); });
        });
    }

    // Puts each screen's first visible count on its entry, and takes away the counts no longer given.
    void showBadges(std::vector<ui::NavigationBadge> const& badges) {
        ui::Navigator& navigator = _frame->navigator();
        // A signed-out frame's navigator lists nothing, and its counts are not a mistake of the document's.
        bool const listing = !navigator.menuEntries().empty();
        std::set<std::string, std::less<>> shown;
        for (ui::NavigationBadge const& badge : badges) {
            if (!shown.insert(badge.screen).second) {
                continue;
            }
            bool const listed =
                navigator.setBadge(badge.screen, ui::NavigatorBadge{.text = badge.text, .tone = badge.tone});
            if (!listed && listing && _unlistedBadges.insert(badge.screen).second) {
                problem("the app document's navigation counts " + badge.screen +
                        ", which the navigator does not list");
            }
        }
        for (std::string const& screenId : _badged) {
            if (!shown.contains(screenId)) {
                navigator.setBadge(screenId, std::nullopt);
            }
        }
        _badged = std::move(shown);
    }

    // The app document's root for the frame just built, before its first tab: every screen's `app.*` reads it. A
    // refused one is reported, and the screens mount without it.
    void mountApp() {
        if (!_appDocument) {
            return;
        }
        auto root = _host->mountApp(_appDocument);
        if (!root) {
            problem("the app document: " + root.error().reason);
            return;
        }
        _appRoot = std::move(*root);
        _frame->setPrincipalInHead(_appRoot->principalPlacement() == ui::PrincipalPlacement::Head);
    }

    // The sidebar and the top bar, with the principal, while the shell is signed in; the page alone otherwise.
    void showSignedIn() {
        _frame->showSignedIn(_signedIn);
        if (_chatBinding) {
            _chatBinding->refresh();
        }
        _frame->setPrincipal(_signedIn ? _source->principal() : std::string{});
    }

    // The top bar and the navigator follow the active tab: the bar's caption is the screen's title, and its entry is
    // the navigator's current one.
    void showActiveTitle() {
        if (!_frame || !_workspace) {
            return;
        }
        std::optional<std::size_t> const shown = _workspace->active();
        auto const tabs = _workspace->tabs();
        _frame->setTitle(shown && *shown < tabs.size() ? tabs.at(*shown).caption : std::string{});
        _frame->navigator().setCurrent(activeScreen());
        showActiveHead();
    }

    // The top bar's head slot follows the active tab, but only re-mounts on a genuine tab change: onChanged also
    // fires on title/dirty/identity changes, and the mounted row is itself reactive to a head's own
    // subtitle/status/actions, so those update in place with no re-mount needed. Comparing the tab's id, not its
    // index: an index is a position in the tab bar, not an identity, and is unsafe to compare across a close (two
    // different tabs can share the same index at different times, and the same tab can shift index without
    // changing).
    void showActiveHead() {
        if (_headInPage) {
            // The head is the page's, but the page area is still the frame's: it is drawn on the surface the active
            // screen asks for. The read tracks the active tab, so one effect follows every tab change.
            if (!_pageSurface) {
                _pageSurface = std::make_unique<reactive::Effect>(
                    _context->runtime(), [this] { _frame->setPageSurface(_workspace->activePageSurface()); });
            }
            return;
        }
        std::optional<ui::WorkspaceTabId> const active = _workspace->model().active().peek();
        if (active == _headTab) {
            return;
        }
        _headTab = active;
        _pageInset.reset();
        _titleSpans.reset();
        _headShown.reset();
        _headLayout.reset();
        ui::HeadParts parts = _workspace->headPartsForActive();
        _headEyebrow.emplace(_context->runtime(), *_backend, std::move(parts.eyebrow), &_frame->headEyebrowSlot());
        _headLead.emplace(_context->runtime(), *_backend, std::move(parts.lead), &_frame->headLeadSlot());
        _headInline.emplace(_context->runtime(), *_backend, std::move(parts.inlineLead), &_frame->headInlineSlot());
        _head.emplace(_context->runtime(), *_backend, std::move(parts.trail), &_frame->headSlot());
        // The head's slots show while the active tab's head shows anything; the frame cannot tell from the rows
        // they hold.
        _headShown = std::make_unique<reactive::Effect>(
            _context->runtime(), [this] { _frame->setHeadShown(_workspace->activeHeadShown()); });
        // How the head lays out follows the screen's own state, which a width change can flip: where the lead sits,
        // whether the head is one line to centre, whether the page continues the head's block, and the surfaces the
        // screen asks for.
        _headLayout = std::make_unique<reactive::Effect>(_context->runtime(), [this] {
            _frame->setLeadInline(_workspace->activeLeadPlacement() == ui::LeadPlacement::Inline);
            _frame->setTitleRole(_workspace->activeTitleRole());
            _frame->setHeadOneLine(_workspace->activeHeadOneLine());
            _frame->setTrailEnd(_workspace->activeHeadTrailEnd());
            _frame->setHeadJoined(_workspace->activeHeadJoined());
            _frame->setHeadSurface(_workspace->activeHeadSurface());
            _frame->setPageSurface(_workspace->activePageSurface());
        });
        // The page is inset unless the shown screen insets itself, and follows a width change or a state change of
        // the screen.
        _pageInset = std::make_unique<reactive::Effect>(
            _context->runtime(), [this] { _frame->setPageInset(_workspace->activePageInset()); });
        // The title's runs follow the screen's state, which a callback on the tab's caption does not hear.
        _titleSpans = std::make_unique<reactive::Effect>(
            _context->runtime(), [this] { _frame->setTitleSpans(_workspace->activeTitleSpans()); });
    }

    // The head row's own mount and its comparison key, always reset together: resetting one without the other would
    // leave the guard above comparing against a tab id from a Workspace instance that no longer exists.
    void resetHead() {
        _pageSurface.reset();
        _pageInset.reset();
        _titleSpans.reset();
        _headShown.reset();
        _headLayout.reset();
        _head.reset();
        _headInline.reset();
        _headLead.reset();
        _headEyebrow.reset();
        _headTab.reset();
    }

    // The screen id of the active tab; empty with none.
    [[nodiscard]] std::string activeScreen() const {
        if (!_workspace) {
            return {};
        }
        std::optional<std::size_t> const shown = _workspace->active();
        auto const tabs = _workspace->tabs();
        return shown && *shown < tabs.size() ? tabs.at(*shown).screenId : std::string{};
    }

    // The documents of every screen the catalog lists, loaded against its facts; a screen whose document does not
    // load is reported and left out.
    // Any application series type is accepted: the server checked each document against the types it registers, and
    // this process need not link them.
    void loadDocuments(ui::Bundle const& bundle) {
        _documents.clear();
        _generated.clear();
        _appDocument.reset();
        ui::Catalog const catalog = _source->catalog();
        if (auto const app = bundle.documents.find(ui::kAppFile); app != bundle.documents.end()) {
            auto loaded = ui::loadDocumentText(app->second,
                                               ui::LoadOptions{.catalog = catalog, .chartTypes = ui::ChartTypes::Any});
            if (loaded) {
                _appDocument = std::make_shared<ui::Document const>(std::move(*loaded));
            } else {
                problem(loaded.error().message());
            }
        }
        // The source's lookup, so an in-process source's registry load stands for the mount's when it would repeat.
        auto const documents = _source->documents([this](ui::Refusal const& refusal) { problem(refusal.message()); });
        for (std::string const& screenId : _source->screens()) {
            if (std::shared_ptr<ui::Document const> document = documents(screenId)) {
                _documents.emplace(screenId, std::move(document));
            }
        }
    }

    // The first screen the catalog lists that loaded: signed in, the first that is not public; signed out, the first
    // that is, such as the login screen; either way, the first at all when there is none such.
    [[nodiscard]] std::string firstScreen(bool signedIn) const {
        std::string fallback;
        for (std::string const& screenId : _source->screens()) {
            if (!_documents.contains(screenId)) {
                continue;
            }
            if (_source->isPublic(screenId) != signedIn) {
                return screenId;
            }
            if (fallback.empty()) {
                fallback = screenId;
            }
        }
        return fallback;
    }

    // Runs @p change, which installs a session and reloads the catalog, holding navigation until the catalog is
    // current; then mounts the navigation that waited, or keeps a screen that signed in in place, or mounts the start
    // screen for the new session: after a sign-in the first screen that is not public, after a sign-out the first that
    // is.
    // NOLINTNEXTLINE(readability-function-cognitive-complexity): the steps of one session change, in order.
    void reloadThen(bool signingIn, std::function<void(std::function<void(bool)>)> const& change) {
        _reloading = true;
        if (std::optional<ui::NavigateRequest> const dropped = std::exchange(_pending, std::nullopt)) {
            settle(*dropped);
        }
        // NOLINTNEXTLINE(readability-function-cognitive-complexity): as the function around it
        change([this, signingIn, alive = std::weak_ptr<bool>{_alive}](bool loaded) {
            // Posted, even when the reload answered at once: the document that signed in may still ask to navigate
            // in the same handler, and that navigation is what this mounts.
            _context->executor().post([this, signingIn, loaded, alive] {
                auto const live = alive.lock();
                if (live == nullptr || !*live) {
                    return;
                }
                _reloading = false;
                _signingOut = false;
                if (!loaded || _source->bundle() == nullptr) {
                    show("The session changed, and its screens could not be loaded.");
                    return;
                }
                loadDocuments(*_source->bundle());
                installCatalogues();
                showPermitted();
                _changed = true;
                _signedIn = signingIn;
                // A screen that signed in in place stays when it is still listed and the new session has no screen
                // of its own to start on; the frame is rebuilt for the new catalog either way, so it is reopened.
                std::string const kept = signingIn ? activeScreen() : std::string{};
                ui::ScreenHandle const* const keptHandle =
                    signingIn && _workspace ? _workspace->activeHandle() : nullptr;
                ui::ParamMap const keptParams =
                    keptHandle == nullptr ? ui::ParamMap{}
                                          : ui::DocumentScreenHost::paramsOf(*keptHandle).value_or(ui::ParamMap{});
                buildFrame();
                // The route the page was opened with, which the signed-out catalog did not list, is tried once more
                // with the new session's, before a navigation the sign-in asked for: the link is what the user came
                // for. A move back or forward made during the reload is tried the same way.
                bool const opened = openWanted();
                if (signingIn) {
                    _wanted.clear();
                }
                // A custom screen's fetch still in flight keeps the navigation that waited: its answer decides.
                if (opened && _fetchingRoute) {
                    return;
                }
                auto const pending = std::exchange(_pending, std::nullopt);
                if (opened) {
                    return;
                }
                if (pending) {
                    open(*pending);
                    return;
                }
                // A screen that signed in in place, and is still listed, stays as it is, unless it is a public login
                // screen and the new session has a screen of its own to start on.
                std::string const start = firstScreen(signingIn);
                bool const keep = !kept.empty() && _documents.contains(kept) &&
                                  (!_source->isPublic(kept) || start.empty() || _source->isPublic(start));
                mount(keep ? kept : start, keep ? keptParams : ui::ParamMap{});
            });
        });
    }

    // A document's navigation. One a sign-in asks for waits for the catalog the sign-in reloads, which lists the
    // screen, and one that replaces it mounts nothing. Otherwise it is posted: the current screen is replaced, which
    // must not happen inside the handler of one of its own elements.
    void navigate(ui::NavigateRequest request) {
        if (_reloading) {
            if (_pending) {
                settle(*_pending);
            }
            _pending = std::move(request);
            return;
        }
        _context->executor().post([alive = std::weak_ptr<bool>{_alive}, this, request = std::move(request)] {
            if (auto const live = alive.lock(); live != nullptr && *live) {
                open(request);
            }
        });
    }

    // Opens what a document's navigation asks for: a document screen as a dialog or a drawer over the tabs when `as`
    // says so, anything else as a tab. A host screen and `as: window` open as a tab, which is reported once. A call
    // whose navigation mounted no document screen (a focused tab, a refused mount, a host screen) is cancelled, so
    // its opener is answered and no later mount answers it.
    void open(ui::NavigateRequest const& request) {
        ui::ParamMap const params = paramsOf(request);
        bool const overlay = request.as == "dialog" || request.as == "drawer";
        bool const hostScreen = isHostScreen(request.screen);
        if (overlay && !hostScreen && _workspace) {
            _message.reset();
            if (auto const shown = _workspace->openOverlay(request); !shown) {
                problem("Cannot open " + shown.error().screenId + ": " + shown.error().reason);
                settle(request);
            }
            return;
        }
        if (overlay && _hostAsOverlay.insert(request.screen).second) {
            problem(request.screen + " is a host screen: it opens as a tab, not as a " + request.as);
        }
        if (request.as == "window" && !_windowReported) {
            _windowReported = true;
            problem("`as: window` opens a tab: this client has one window");
        }
        bool const mounted = mount(request.screen, params);
        if (!mounted || hostScreen) {
            settle(request);
        }
    }

    // Cancels the call of a navigation that mounted no document screen; one that filed none is left alone.
    void settle(ui::NavigateRequest const& request) {
        if (request.call && _host) {
            _host->settleCall(request.screen, paramsOf(request));
        }
    }

    // Whether the catalog names a host screen for @p screenId, as the explorer is.
    [[nodiscard]] bool isHostScreen(std::string_view screenId) const {
        if (screenId == kExplorer) {
            return true;
        }
        ui::CatalogReply const* const catalog = _source == nullptr ? nullptr : _source->catalogReply();
        if (catalog == nullptr) {
            return false;
        }
        auto const entry = std::ranges::find(catalog->entries, screenId, &ui::CatalogEntry::id);
        return entry != catalog->entries.end() && entry->host.has_value() && !entry->host->empty();
    }

    // Opens a screen as a tab, or focuses the tab that already shows it; answers whether a screen was mounted, and
    // tells the person why when it was refused.
    bool mount(std::string const& screenId, ui::ParamMap const& params) {
        return mountOrTell(screenId, params).value_or(false);
    }

    // As `mount`, for a choice made in the frame: while a session change is under way the frame, its navigator and its
    // search are the old session's, and what they name is not opened.
    void mountFromFrame(std::string const& screenId, ui::ParamMap const& params) {
        if (!_reloading) {
            static_cast<void>(mount(screenId, params));
        }
    }

    // As `mount`, but a refusal, which was shown, is nothing.
    std::optional<bool> mountOrTell(std::string const& screenId, ui::ParamMap const& params) {
        auto const opened = tryMount(screenId, params);
        if (!opened) {
            std::string const text = "Cannot open " + screenId + ": " + opened.error();
            // The open tabs stay: a refusal replaces the page only when it shows no screen anyway.
            if (_workspace && _frame != nullptr && !_workspace->tabs().empty()) {
                problem(text);
                _frame->showToast(text, ui::Tone::Err);
            } else {
                show(text);
            }
            return std::nullopt;
        }
        return *opened;
    }

    // As `mount`, but the refusal is answered, not shown.
    std::expected<bool, std::string> tryMount(std::string const& screenId, ui::ParamMap const& params) {
        ++_navigations;
        _message.reset();
        // The client's own documents (the chat panel, the tour card) belong to the frame: a route or a navigation to
        // one must not open it as a tab.
        if (ui::ReservedClientId const* const reserved = ui::reservedClientId(screenId)) {
            return std::unexpected(std::string{reserved->owner} + " is not a screen to open");
        }
        if (!_workspace) {
            buildFrame();
        }
        // A screen that reads the scope mounts once the switcher has answered, so none fetches unscoped.
        if (_parts && !_contextReady) {
            _deferred = std::pair{screenId, params};
            _message.emplace(
                _context->runtime(), *_backend,
                ui::busy(ui::Busy{.active = true,
                                  .label = ui::shellText("morph.shell.loading", _session->formattingNow()),
                                  .common = {.testId = "shell_loading"}}),
                &_frame->page());
            return false;
        }
        // Opening a screen that is not public, by a route or a navigation, is using it as the principal the source
        // holds: the frame shows its chrome as it does for a start screen named so.
        auto const opened = _workspace->openTab(screenId, params);
        if (!opened) {
            return std::unexpected(opened.error().reason);
        }
        if (!_signedIn && !_source->isPublic(screenId)) {
            _signedIn = true;
            showSignedIn();
        }
        // A tab focused in place of a new one keeps its own params, which are what the page shows.
        showRoute(screenId, opened->mounted ? params : activeParams().value_or(params));
        if (_options.onMounted) {
            _options.onMounted(screenId);
        }
        return opened->mounted;
    }

    // The params the active tab was opened with; nothing for a tab that shows no document screen.
    [[nodiscard]] std::optional<ui::ParamMap> activeParams() const {
        ui::ScreenHandle const* const handle = _workspace ? _workspace->activeHandle() : nullptr;
        return handle == nullptr ? std::nullopt : ui::DocumentScreenHost::paramsOf(*handle);
    }

    // Writes the address of the screen now shown.
    void showRoute(std::string const& screenId, ui::ParamMap const& params) {
        if (_routes) {
            auto const route = _host->routeOf(screenId, params);
            _routes->shown(route ? *route : std::string{});
        }
    }

    // A route to a custom screen whose document is not fetched yet: fetched, then opened; or the person is told it was
    // not restored and the start screen opens. A refusal while signed out is a screen the catalog does not list yet:
    // the route is kept and tried again after the sign-in. Answers whether the route was one.
    // NOLINTNEXTLINE(readability-function-cognitive-complexity): the route, its fetch and each reason it is not opened, in order
    bool openCustomRoute(std::string const& route) {
        std::string const screenId{ui::routeScreen(route)};
        if (!ui::isCustomScreenId(screenId) || _customSync == nullptr) {
            return false;
        }
        if (_customSync->documents().find(screenId) != nullptr) {
            // A broken screen is never mounted, cached or not: its source view opens.
            if (_customChrome != nullptr && _customChrome->isBroken(screenId)) {
                _customChrome->openCustom(screenId, {});
                return true;
            }
            return false;
        }
        _fetchingRoute = true;
        std::uint64_t const number = ++_navigations;
        _routeFetch = number;
        _customSync->open(
            screenId, [this, alive = std::weak_ptr<bool>{_alive}, route, number,
                       screenId](std::expected<std::shared_ptr<ui::Document const>, std::string> const& loaded) {
                auto const live = alive.lock();
                if (live == nullptr || !*live || _host == nullptr) {
                    return;
                }
                if (_routeFetch == number) {
                    _fetchingRoute = false;
                }
                // Another screen was opened, or another route asked for, since: this one is no longer wanted.
                if (number != _navigations) {
                    if (!_fetchingRoute) {
                        if (std::optional<ui::NavigateRequest> const dropped = std::exchange(_pending, std::nullopt)) {
                            settle(*dropped);
                        }
                    }
                    return;
                }
                // A navigation that waited for the fetch: opened when the route did not open, cancelled when it did.
                std::optional<ui::NavigateRequest> const pending = std::exchange(_pending, std::nullopt);
                std::expected<ui::Route, std::string> const parsed =
                    loaded ? _host->parseRoute(route)
                           : std::expected<ui::Route, std::string>{std::unexpected(loaded.error())};
                if (parsed) {
                    mount(parsed->screen, parsed->params);
                    if (pending) {
                        settle(*pending);
                    }
                    return;
                }
                if (!_signedIn) {
                    _wanted = route;
                } else if (_frame != nullptr) {
                    _frame->showToast("The custom screen " + screenId + " was not restored: " + parsed.error(),
                                      ui::Tone::Warn);
                }
                if (pending) {
                    open(*pending);
                } else {
                    mountStart();
                }
            });
        return true;
    }

    // Opens the route the history held at start, once the catalog lists its screen.
    bool openWanted() {
        if (_wanted.empty()) {
            return false;
        }
        std::string const wanted = std::exchange(_wanted, std::string{});
        if (openCustomRoute(wanted)) {
            return true;
        }
        auto const route = _host->parseRoute(wanted);
        if (!route || (!_documents.contains(route->screen) && !ui::isCustomScreenId(route->screen))) {
            _wanted = wanted;
            return false;
        }
        mount(route->screen, route->params);
        return true;
    }

    // Mounts the start screen: the one asked for at start, until a session change; then the new session's.
    void mountStart() {
        if (!_changed) {
            mount(_options.startScreen.empty() ? firstScreen(false) : _options.startScreen,
                  _options.startScreen.empty() ? ui::ParamMap{} : _options.startParams);
        } else {
            mount(firstScreen(_signedIn), {});
        }
    }

    // Opens the route of the history entry the user moved to, or the start screen for a route this session cannot
    // open: an unknown screen, a param that does not parse, a screen the catalog does not list.
    void openRoute(std::string const& route) {
        if (_host == nullptr) {
            return;
        }
        if (_reloading) {
            _wanted = route;  // opened once the catalog is current
            return;
        }
        if (openCustomRoute(route)) {
            return;
        }
        auto const parsed = _host->parseRoute(route);
        if (parsed && (_documents.contains(parsed->screen) || ui::isCustomScreenId(parsed->screen))) {
            mount(parsed->screen, parsed->params);
            return;
        }
        mountStart();
    }

    // Loads the documents a development poll found changed and remounts the shown screen when its own changed; a
    // document that does not load, or that the interpreter refuses, keeps the old one and is reported.
    void reloadChanged(std::vector<std::string> const& changed) {
        if (_host == nullptr || _source->bundle() == nullptr || _reloading) {
            return;
        }
        // The poll answers only for a bundle that changed, and a catalogue is not a document: the catalogues are
        // read again whether or not a document changed, so a catalogue-only change reaches every `t` and the
        // navigator.
        installCatalogues();
        relabel();
        // The new catalog's list, before a document that reads it is mounted.
        showPermitted();
        if (changed.empty()) {
            return;
        }
        std::vector<ui::MountedScreen> mounted;
        if (_workspace) {
            auto const tabs = _workspace->tabs();
            for (std::size_t index = 0; index < tabs.size(); ++index) {
                mounted.push_back(
                    ui::MountedScreen{.screenId = tabs.at(index).screenId, .handle = _workspace->handleOf(index)});
            }
        }
        reloadApp(changed);
        ui::ReloadOutcome const outcome =
            ui::reloadDocuments(changed, *_source->bundle(),
                                ui::LoadOptions{.catalog = _source->catalog(), .chartTypes = ui::ChartTypes::Any},
                                _documents, *_host, mounted);
        for (ui::Refusal const& refusal : outcome.refused) {
            problem("reload refused: " + refusal.message());
        }
        if (_options.onReloaded) {
            _options.onReloaded(outcome.remounted);
        }
    }

    // A changed app document is loaded and reported; the mounted root keeps the old one, and the new one is mounted
    // at the next frame build, since remounting the root would reset the state every open screen reads.
    void reloadApp(std::vector<std::string> const& changed) {
        if (std::ranges::find(changed, ui::kAppFile) == changed.end()) {
            return;
        }
        auto const text = _source->bundle()->documents.find(ui::kAppFile);
        if (text == _source->bundle()->documents.end()) {
            return;
        }
        auto loaded = ui::loadDocumentText(
            text->second, ui::LoadOptions{.catalog = _source->catalog(), .chartTypes = ui::ChartTypes::Any});
        if (!loaded) {
            problem("reload refused: " + loaded.error().message());
            return;
        }
        _appDocument = std::make_shared<ui::Document const>(std::move(*loaded));
        problem("the app document changed; it takes effect at the next sign-in or sign-out");
    }

    void unmount() {
        _message.reset();
        if (_workspace) {
            _workspace->forceCloseAll();
        }
    }

    void problem(std::string const& text) const {
        if (_options.onProblem) {
            _options.onProblem(text);
        }
    }

    ui::AppContext* _context;
    ui::IViewBackend* _backend;
    ShellOptions _options;
    std::shared_ptr<bool> _alive = std::make_shared<bool>(true);
    Source* _source = nullptr;
    bool _reloading = false;
    // From a sign-out until its reload settled: another one meanwhile is the same one.
    bool _signingOut = false;
    // Counts what opened a screen, so an answer that comes late opens nothing over what came after it.
    std::uint64_t _navigations = 0;
    // The navigation of the custom route being fetched last.
    std::uint64_t _routeFetch = 0;
    // The navigation a sign-in asked for, held until the catalog it reloads is current.
    std::optional<ui::NavigateRequest> _pending;
    // The host screens a navigation asked for as a dialog or drawer, each reported once, and whether `as: window`
    // was.
    std::set<std::string, std::less<>> _hostAsOverlay;
    bool _windowReported = false;
    std::map<std::string, std::shared_ptr<ui::Document const>, std::less<>> _documents;
    // The app document: mounted as the session's root scope with each frame, and read by the explorer.
    std::shared_ptr<ui::Document const> _appDocument;
    // The documents the explorer generates for "Try it", by their screen ids.
    std::map<std::string, std::shared_ptr<ui::Document const>, std::less<>> _generated;
    ui::ScreenHostRegistry _hosts;
    // What the client's own documents (the chat panel, the tour card) and `tour.start` read and run; it outlives the
    // session it is connected to.
    ui::HostVocabulary _chatHost;
    std::unique_ptr<ui::Session> _session;
    // The bundle's message catalogues, read again with each bundle load; the navigator's labels read them.
    ui::MessageCatalogues _catalogues;
    // The locales already reported as having no formatting facts.
    std::set<std::string, std::less<>> _missingFacts;
    // The catalogue problems already reported.
    std::set<std::string, std::less<>> _reportedCatalogueProblems;
    // Whether the source's connection-state listener is registered.
    bool _followingConnection = false;
    ui::ConnectionState _connection = ui::ConnectionState::Connected;
    reactive::TimerHandle _offlineTimer;
    // Whether the source's connect and event listeners are registered.
    bool _listening = false;
    std::uint64_t _connections = 0;  // the source's, when its listeners last ran
    std::unique_ptr<ApplicationHost> _application;
    std::unique_ptr<Host> _host;
    // The client of the server's custom screens, and their chrome over each frame's workspace. After the host, which
    // the chrome mounts drafts through, so they go before it; the frame and the workspace go before them.
    std::unique_ptr<ui::CustomScreenSync> _customSync;
    std::unique_ptr<ui::CustomScreenChrome> _customChrome;
    // The client of the server's runtime tours, over the screens' own dispatcher; it outlives frames and is reset with
    // each one, since what it listed is the old session's.
    std::unique_ptr<ui::TourSync> _tourSync;
    // Counts the workspaces built, so a turn's tab is told from a tab of a later workspace with the same number.
    std::uint64_t _workspaceNumber = 0;
    // What the chat panel dictates with; made once, before the binding, which goes first.
    std::unique_ptr<ui::chat::IDictationRecorder> _recorder;
    std::unique_ptr<ui::chat::ChatClient> _chat;
    std::unique_ptr<ui::chat::ChatPanelBinding> _chatBinding;
    std::unique_ptr<ui::ShellFrame> _frame;
    // The panel document, mounted into the frame's chat slot, so it goes before the frame.
    std::unique_ptr<ui::ScreenHandle> _chatPanel;
    // What a tour reaches of this shell; it holds nothing of its own.
    Tours _tourShell{*this};
    // Connects the tour card and `tour.start` to the frame's controller. Made once, like the chat's binding, since the
    // vocabulary it registers in outlives frames.
    std::unique_ptr<ui::TourCardBinding> _tourBinding;
    // The frame's tour controller, the card mounted in its spotlight, and what follows the Tours menu: rebuilt with
    // each frame (`resetTours`), before the frame and the app root they read go.
    std::unique_ptr<ui::TourController> _tours;
    std::unique_ptr<ui::ScreenHandle> _tourCard;
    std::unique_ptr<reactive::Effect> _toursMenu;
    std::unique_ptr<ui::Workspace> _workspace;
    // The app document's root for the current frame; destroyed after the tabs that read it.
    std::unique_ptr<ui::AppRoot> _appRoot;
    // Copies the root's navigation counts onto the frame's navigator; goes before either.
    std::unique_ptr<reactive::Effect> _badges;
    // The screens whose entries hold a count now, and those a count named that the navigator does not list, each
    // reported once.
    std::set<std::string, std::less<>> _badged;
    std::set<std::string, std::less<>> _unlistedBadges;
    std::optional<ui::Mounted> _message;
    // The declared parts' model and what follows it; they go before the app root and the frame they read.
    std::unique_ptr<ui::ShellPartsBinding> _parts;
    // The screen that waits for the switcher's first answer, and whether the answer is in.
    std::optional<std::pair<std::string, ui::ParamMap>> _deferred;
    bool _contextReady = true;
    // Whether the screens' heads are in their pages, because the top bar holds the declared parts.
    bool _headInPage = false;

    // The active tab's head row, mounted into the frame's top-bar slot; reset together with its own comparison key
    // (never one without the other) ahead of _workspace, since both are built from the Workspace's own data and
    // mounted into the ShellFrame.
    std::optional<ui::Mounted> _head;
    // The eyebrow of the head, mounted beside `_head`, the trail.
    std::optional<ui::Mounted> _headEyebrow;
    // The lead of the head, mounted beside `_head`, the trail.
    std::optional<ui::Mounted> _headLead;
    // The lead of the head while it sits on the title's line, mounted beside `_head`.
    std::optional<ui::Mounted> _headInline;
    // Shows the frame's head slots while the active tab's head has content; goes with `_head`.
    std::unique_ptr<reactive::Effect> _headShown;
    // Lays the frame's head out for the active screen (lead place, one line, joined, surface); goes with `_head`.
    std::unique_ptr<reactive::Effect> _headLayout;
    // Insets the frame's page unless the active screen does; goes with `_head`.
    std::unique_ptr<reactive::Effect> _pageInset;
    // Shows the frame's title as the active tab's runs; goes with `_head`.
    std::unique_ptr<reactive::Effect> _titleSpans;
    // Draws the frame's page area on the active screen's page surface while the head is in the page; reset with the
    // head, ahead of the workspace it reads.
    std::unique_ptr<reactive::Effect> _pageSurface;
    std::optional<ui::WorkspaceTabId> _headTab;
    // Whether a sign-in or sign-out has reloaded the catalog, and whether the session is now signed in.
    bool _changed = false;
    bool _signedIn = false;
    std::string _wanted;
    bool _fetchingRoute = false;
    // The development poll's timer.
    std::optional<reactive::TimerHandle> _poll;
    // Last, so it stops following the history before anything it opens screens with is gone.
    std::optional<ui::RouteHistory> _routes;
};

}  // namespace

std::optional<SignedIn> defaultSignIn(ui::Value const& reply) {
    ui::ValueRecord const* const record = reply.asRecord();
    if (record == nullptr) {
        return std::nullopt;
    }
    auto const accepted = record->find("ok");
    if (accepted != record->end() && accepted->second.asBool() != nullptr && !*accepted->second.asBool()) {
        return std::nullopt;
    }
    auto const text = [record](char const* field) {
        auto const found = record->find(field);
        std::string const* const value = found == record->end() ? nullptr : found->second.asString();
        return value == nullptr ? std::string{} : *value;
    };
    std::string principal = text("principal");
    if (principal.empty()) {
        return std::nullopt;
    }
    return SignedIn{.principal = std::move(principal), .token = text("token")};
}

ApplicationHost::ApplicationHost(Source& source, SignInMapper signIn, std::filesystem::path downloads,
                                 std::function<void(SignedIn)> signedIn, std::function<void()> signedOut,
                                 std::function<void(std::string const&)> onProblem)
    : _source{&source},
      _signIn{std::move(signIn)},
      _downloads{std::move(downloads)},
      _signedIn{std::move(signedIn)},
      _signedOut{std::move(signedOut)},
      _onProblem{std::move(onProblem)} {
    if (!_signIn) {
        throw std::invalid_argument{"morph::client::ApplicationHost: the sign-in mapper is empty"};
    }
}

bool ApplicationHost::signIn(ui::Value const& reply) {
    std::optional<SignedIn> mapped = _signIn(reply);
    if (!mapped) {
        return false;
    }
    // A mapper that answers no principal would install an anonymous session as if it were a sign-in.
    if (mapped->principal.empty()) {
        if (_onProblem) {
            _onProblem("sign-in mapper answered no principal");
        }
        return false;
    }
    if (_signedIn) {
        _signedIn(*std::move(mapped));
    }
    return true;
}

void ApplicationHost::signOut() {
    // A signed-out client holds no file the user picked.
    if (_browserFiles) {
        _browserFiles->releaseAll();
    }
    if (_signedOut) {
        _signedOut();
    }
}

void ApplicationHost::setBrowserFiles(std::shared_ptr<IBrowserFiles> files) { _browserFiles = std::move(files); }

void ApplicationHost::setPermissionsSink(std::function<void()> sink) { _permissionsSink = std::move(sink); }

void ApplicationHost::permissionsStale() {
    if (_permissionsSink) {
        _permissionsSink();
    }
}

void ApplicationHost::setBrowserSaver(std::function<void(BrowserFile const&)> saver) {
    _browserSaver = std::move(saver);
}

namespace {

/// The first file of a command's `file`: a token the table of the browser's files holds, with the file it stands for.
struct BrowserPick {
    std::string token;
    BrowserFile const* file = nullptr;
};

std::optional<BrowserPick> browserPick(IBrowserFiles const* table, ui::Value const& file) {
    if (table == nullptr) {
        return std::nullopt;
    }
    ui::ValueList const* const list = file.asList();
    ui::Value const& first = list != nullptr && !list->empty() ? list->front() : file;
    std::string const* const text = first.asString();
    if (text == nullptr || !isBrowserFileToken(*text)) {
        return std::nullopt;
    }
    return BrowserPick{.token = *text, .file = table->find(*text)};
}

}  // namespace

bool ApplicationHost::uploadFor(ui::UploadRequest const& request, std::function<void(ui::Value)> progress,
                                std::function<void(std::expected<ui::Value, std::string>)> done) {
    auto const files = _source->files();
    if (!files) {
        return false;
    }
    std::string name;
    std::string bytes;
    if (std::optional<BrowserPick> const picked = browserPick(_browserFiles.get(), request.file)) {
        if (picked->file == nullptr) {
            done(std::unexpected("the picked file is no longer available"));
            return true;
        }
        // The table keeps the file, since a retry or a later read needs it: the upload takes a copy.
        name = picked->file->name;
        bytes = picked->file->bytes;
    } else {
        auto const path = pickedPath(request.file);
        if (!path) {
            return false;
        }
        auto read = readWhole(*path);
        if (!read) {
            done(std::unexpected(std::move(read.error())));
            return true;
        }
        name = utf8Of(path->filename());
        bytes = std::move(*read);
    }
    files->upload(
        ui::FileInfo{.name = validUtf8(name), .type = "application/octet-stream", .size = 0}, std::move(bytes),
        request.modelType, request.action,
        [progress = std::move(progress)](double fraction) {
            if (progress) {
                // An exact fraction at two places: a document's values are never floating point.
                auto const percent = static_cast<std::int64_t>(std::llround(fraction * 100.0));
                progress(ui::Value{ui::Decimal{
                    math::Rational{math::Numerator{percent}, math::Denominator{100}, math::DecimalPlaces{2}}}});
            }
        },
        [done = std::move(done)](std::expected<std::string, std::string> ref) {
            done(ref ? std::expected<ui::Value, std::string>{ui::Value{*ref}}
                     : std::expected<ui::Value, std::string>{std::unexpected(ref.error())});
        });
    return true;
}

bool ApplicationHost::download(ui::Value const& file, std::string const& option, ui::Value const& name,
                               std::function<void(std::expected<ui::Value, std::string>)> done) {
    auto const files = _source->files();
    std::string const* const ref = file.asString();
    if (!files || ref == nullptr || option == "preview") {
        return false;
    }
    std::string const* const suggested = name.asString();
    files->download(
        *ref, {},
        [directory = _downloads, suggested = suggested == nullptr ? std::string{} : *suggested, saver = _browserSaver,
         done = std::move(done)](std::expected<ui::DownloadedFile, std::string> got) {
            if (!got) {
                done(std::unexpected(got.error()));
                return;
            }
            if (saver) {
                // The browser's own save, under the suggested name when there is one.
                BrowserFile saved;
                saved.name = suggested.empty() ? got->name : suggested;
                saved.mediaType = got->type;
                saved.bytes = std::move(got->bytes);
                try {
                    saver(saved);
                } catch (std::exception const& thrown) {
                    done(std::unexpected(std::string{"the file could not be saved: "} + thrown.what()));
                    return;
                } catch (...) {
                    done(std::unexpected(std::string{"the file could not be saved"}));
                    return;
                }
                done(ui::Value{saved.name});
                return;
            }
            done(save(directory, suggested, got->name, got->bytes));
        });
    return true;
}

bool ApplicationHost::readFile(ui::Value const& file, std::size_t maxBytes,
                               std::function<void(std::expected<ui::InlineFile, std::string>)> done) {
    if (std::optional<BrowserPick> const picked = browserPick(_browserFiles.get(), file)) {
        if (picked->file == nullptr) {
            done(std::unexpected("the picked file is no longer available"));
            return true;
        }
        if (picked->file->bytes.size() > maxBytes) {
            done(std::unexpected(picked->file->name + " is " + std::to_string(picked->file->bytes.size()) +
                                 " bytes, over the " + std::to_string(maxBytes) + "-byte inline cap"));
            return true;
        }
        ui::InlineFile read;
        read.name = picked->file->name;
        read.mediaType = picked->file->mediaType;
        read.bytes = picked->file->bytes;
        done(std::move(read));
        return true;
    }
    auto const path = pickedPath(file);
    if (!path) {
        return false;
    }
    std::error_code error;
    std::uintmax_t const size = std::filesystem::file_size(*path, error);
    if (error) {
        done(std::unexpected("cannot read " + utf8Of(*path)));
        return true;
    }
    if (size > maxBytes) {
        done(std::unexpected(utf8Of(path->filename()) + " is " + std::to_string(size) + " bytes, over the " +
                             std::to_string(maxBytes) + "-byte inline cap"));
        return true;
    }
    auto read = readWhole(*path);
    if (!read) {
        done(std::unexpected(std::move(read.error())));
        return true;
    }
    done(ui::InlineFile{.name = validUtf8(utf8Of(path->filename())), .mediaType = {}, .bytes = std::move(*read)});
    return true;
}

bool ApplicationHost::fetchFile(ui::Value const& file, std::size_t maxBytes,
                                std::function<void(std::expected<ui::InlineFile, std::string>)> done) {
    auto const files = _source->files();
    std::string const* const ref = file.asString();
    if (!files || ref == nullptr) {
        return false;
    }
    files->download(
        *ref, {},
        [done = std::move(done)](std::expected<ui::DownloadedFile, std::string> got) {
            if (!got) {
                done(std::unexpected(got.error()));
                return;
            }
            ui::InlineFile fetched;
            fetched.name = std::move(got->name);
            fetched.mediaType = std::move(got->type);
            fetched.bytes = std::move(got->bytes);
            done(std::move(fetched));
        },
        maxBytes);
    return true;
}

bool ApplicationHost::saveFile(ui::InlineFile const& file, std::string const& option,
                               std::function<void(std::expected<ui::Value, std::string>)> done) {
    if (option == "preview") {
        return false;
    }
    if (_browserSaver) {
        _browserSaver(BrowserFile{.name = file.name, .mediaType = file.mediaType, .bytes = file.bytes});
        done(ui::Value{file.name});
        return true;
    }
    done(save(_downloads, file.name, file.name, file.bytes));
    return true;
}

void ApplicationHost::setNotifySink(std::function<bool(std::string const&, std::string const&)> sink) {
    _notifySink = std::move(sink);
}

void ApplicationHost::setLocaleSink(std::function<void(std::string const&)> sink) { _localeSink = std::move(sink); }

void ApplicationHost::setLocale(std::string const& locale) {
    if (_localeSink) {
        _localeSink(locale);
    }
}

bool ApplicationHost::notify(std::string const& text, std::string const& role) {
    return _notifySink ? _notifySink(text, role) : InterpreterHost::notify(text, role);
}

std::unique_ptr<ui::MountedShell> mountShell(ui::AppContext& context, ui::IViewBackend& backend,
                                             std::expected<ui::Bundle, ui::ConnectError> opened, Source& source,
                                             ShellOptions options) {
    if (!options.signIn) {
        throw std::invalid_argument{
            "morph::client::mountShell: ShellOptions::signIn is empty; it maps a sign-in reply"};
    }
    auto shell = std::make_unique<Shell>(context, backend, std::move(options));
    if (!opened) {
        shell->show("Cannot open the application: " + opened.error().message);
    } else {
        shell->start(*opened, source);
    }
    return shell;
}

}  // namespace morph::client
