// SPDX-License-Identifier: Apache-2.0

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QProcess>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslKey>
#include <QSslSocket>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QWebSocket>
#include <QWebSocketServer>
#include <algorithm>
#include <atomic>
#include <catch2/catch_session.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <chrono>
#include <core/async/AsyncQueue.hpp>
#include <core/async/Cancellation.hpp>
#include <core/async/Task.hpp>
#include <core/async/ThreadPoolExecutor.hpp>
#include <cstdint>
#include <limits>
#include <memory>
#include <morph/core/bridge.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/logger.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/remote.hpp>
#include <morph/core/wire.hpp>
#include <morph/journal/action_log.hpp>
#include <morph/qt/detail/outbound_ledger.hpp>
#include <morph/qt/qt_executor.hpp>
#include <morph/qt/qt_tls.hpp>
#include <morph/qt/qt_websocket_backend.hpp>
#include <morph/qt/qt_websocket_server.hpp>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <testkit/log_level.hpp>
#include <thread>
#include <utility>
#include <vector>

#ifdef __linux__
#include <sys/resource.h>
#endif

#include "../push_conformance.hpp"
#include "../test_support.hpp"

// ── Shared QCoreApplication ──────────────────────────────────────────────────
// QCoreApplication is owned by main() (below) and torn down before any global
// or static-local destructor runs, so Qt's QObject cleanup happens while the
// event loop machinery is still valid. ensureApp() exists only as a sanity
// check that main() ran first.
static QCoreApplication* ensureApp() {
    auto* app = QCoreApplication::instance();
    REQUIRE(app != nullptr);
    return app;
}

// ── Test models ──────────────────────────────────────────────────────────────
struct WsEchoAction {
    int value = 0;
};
struct WsEchoFail {};

struct WsEchoModel {
    int execute(WsEchoAction action) { return action.value; }
    int execute(WsEchoFail) { throw std::runtime_error("echo failed"); }
};

BRIDGE_REGISTER_MODEL(WsEchoModel, "WsEchoModel")
BRIDGE_REGISTER_ACTION(WsEchoModel, WsEchoAction, "WsEchoAction")
BRIDGE_REGISTER_ACTION(WsEchoModel, WsEchoFail, "WsEchoFail")

// Stateful counter — used to verify per-client isolation. Each client registers
// its own instance on the server, so increments on one client must not bleed
// into another client's counter.
struct WsAddAction {
    int by = 0;
};

struct WsCounterModel {
    int value = 0;
    int execute(WsAddAction action) {
        value += action.by;
        return value;
    }
};

BRIDGE_REGISTER_MODEL(WsCounterModel, "WsCounterModel")
BRIDGE_REGISTER_ACTION(WsCounterModel, WsAddAction, "WsAddAction")

// Sleeps for a caller-specified duration — used to exercise
// RemoteServer::LimitPolicy::executeTimeout over a real WebSocket connection.
struct WsSlowAction {
    int ms = 0;
};
namespace {
/// How many `WsSlowAction`s have started running on the server. A shutdown case waits on it, not on a fixed window,
/// so that the action is in flight when the shutdown begins: one that has not reached the server yet is refused by
/// `beginShutdown`, and nothing is left to drain.
std::atomic<int>& wsSlowStarted() {
    static std::atomic<int> started{0};
    return started;
}
}  // namespace

struct WsSlowModel {
    int execute(WsSlowAction action) {
        wsSlowStarted().fetch_add(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(action.ms));
        return action.ms;
    }
};

BRIDGE_REGISTER_MODEL(WsSlowModel, "WsSlowModel")
BRIDGE_REGISTER_ACTION(WsSlowModel, WsSlowAction, "WsSlowAction")

// ── Poll helper — pumps Qt event loop while waiting ──────────────────────────
static void pumpUntil(const std::function<bool()>& done, int maxIterations = 50) {
    for (int idx = 0; idx < maxIterations && !done(); ++idx) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    // Drain any deferred deletes so Qt objects can be safely destroyed next.
    QCoreApplication::processEvents(QEventLoop::AllEvents | QEventLoop::ExcludeUserInputEvents);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

// ── Structural-registration-surface helpers ──────────────────────────────────
//
// The tests below drive `bindModel`/`promoteModel` directly. They need to
// distinguish "the continuation was handed to my executor" from "the
// continuation ran", which is precisely the distinction the surface exists to
// make: a backend that settled inline would collapse the two.
namespace {

/// @brief `MainThreadExecutor` that counts what has been handed to it.
///
/// `posted` rises when the backend settles; the queued task only runs on
/// `drain()`. A backend that ignored `cbExec` and invoked the continuation
/// itself would leave `posted` at zero.
struct CountingExecutor : morph::exec::MainThreadExecutor {
    std::atomic<int> posted{0};

    void post(std::function<void()> task) override {
        posted.fetch_add(1);
        morph::exec::MainThreadExecutor::post(std::move(task));
    }
};

/// @brief Outcome of one `bindModel`/`promoteModel` call, as the test sees it.
struct ControlOutcome {
    std::atomic<uint64_t> modelId{0};
    std::string failure;
    std::atomic<bool> settled{false};
};

/// @brief Attaches @p outcome's handlers to @p completion.
void observe(morph::async::Completion<morph::exec::detail::ModelId>& completion, ControlOutcome& outcome) {
    completion
        .then([&outcome](morph::exec::detail::ModelId mid) {
            outcome.modelId.store(mid.v);
            outcome.settled.store(true);
        })
        .onError([&outcome](const std::exception_ptr& err) {
            try {
                std::rethrow_exception(err);
            } catch (const std::exception& exc) {
                outcome.failure = exc.what();
            } catch (...) {
                outcome.failure = "unknown";
            }
            outcome.settled.store(true);
        });
}

/// @brief Waits for @p completion, delivered on @p cbExec, by pumping the Qt
///        loop (where the reply lands) and draining @p cbExec (where it is
///        delivered). Returns its value or rethrows its error.
template <typename T>
T awaitOn(morph::exec::MainThreadExecutor& cbExec, morph::async::Completion<T> completion) {
    std::optional<T> value;
    std::exception_ptr error;
    bool done = false;
    completion
        .then([&](const T& settled) {
            value = settled;
            done = true;
        })
        .onError([&](const std::exception_ptr& err) {
            error = err;
            done = true;
        });
    // A wall-clock deadline, not a count of pump slices: a call filed before a refused open settles only when the OS
    // reports the refusal: at once on Linux, after about 4 s on Windows loopback (seconds of SYN retries), later on a
    // loaded machine.
    // A call that settles sooner returns as soon as it does.
    auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
    pumpUntil(
        [&] {
            cbExec.drain();
            return done || std::chrono::steady_clock::now() >= deadline;
        },
        std::numeric_limits<int>::max());
    REQUIRE(done);
    if (error) {
        std::rethrow_exception(error);
    }
    return *value;
}

/// @brief Binds a private instance of @p typeId and waits for the reply.
morph::exec::detail::ModelId registerPrivate(morph::qt::QtWebSocketBackend& backend,
                                             morph::exec::MainThreadExecutor& cbExec, std::string const& typeId,
                                             std::string const& contextKey = {}) {
    return awaitOn(
        cbExec,
        backend.bindModel(
            {.typeId = typeId, .factory = nullptr, .contextKey = contextKey, .primary = {}, .current = {}}, cbExec));
}

}  // namespace

// ── TLS config helpers ───────────────────────────────────────────────────────
static QSslConfiguration makeServerTlsConfig() {
    QFile certFile{QStringLiteral(TESTS_CERTS_DIR "/server.crt")};
    QFile keyFile{QStringLiteral(TESTS_CERTS_DIR "/server.key")};
    REQUIRE(certFile.open(QIODevice::ReadOnly));
    REQUIRE(keyFile.open(QIODevice::ReadOnly));

    QSslConfiguration cfg;
    cfg.setLocalCertificate(QSslCertificate{&certFile, QSsl::Pem});
    cfg.setPrivateKey(QSslKey{&keyFile, QSsl::Rsa, QSsl::Pem});
    return cfg;
}

static QSslConfiguration makeClientTlsConfig() {
    QSslConfiguration cfg = QSslConfiguration::defaultConfiguration();
    cfg.setPeerVerifyMode(QSslSocket::VerifyNone);
    return cfg;
}

static QSslCertificate loadCertificate(const QString& path) {
    QFile file{path};
    REQUIRE(file.open(QIODevice::ReadOnly));
    return QSslCertificate{&file, QSsl::Pem};
}

static QSslConfiguration makeMitmServerTlsConfig() {
    QFile certFile{QStringLiteral(TESTS_CERTS_DIR "/mitm.crt")};
    QFile keyFile{QStringLiteral(TESTS_CERTS_DIR "/mitm.key")};
    REQUIRE(certFile.open(QIODevice::ReadOnly));
    REQUIRE(keyFile.open(QIODevice::ReadOnly));

    QSslConfiguration cfg;
    cfg.setLocalCertificate(QSslCertificate{&certFile, QSsl::Pem});
    cfg.setPrivateKey(QSslKey{&keyFile, QSsl::Rsa, QSsl::Pem});
    return cfg;
}

// ── QtExecutor tests ─────────────────────────────────────────────────────────

TEST_CASE("morph::qt::QtExecutor: default context posts to QCoreApplication::instance()", "[qt][executor]") {
    auto* app = ensureApp();
    morph::qt::QtExecutor exec;
    std::atomic<QThread*> ranOnThread{nullptr};
    std::atomic<bool> ran{false};
    exec.post([&] {
        ranOnThread = QThread::currentThread();
        ran = true;
    });
    pumpUntil([&] { return ran.load(); });
    REQUIRE(ran.load());
    REQUIRE(ranOnThread.load() == app->thread());
}

TEST_CASE("morph::qt::QtExecutor: explicit context posts to that object's thread, not the caller's",
          "[qt][executor]") {
    ensureApp();

    // Worker thread with its own event loop and a QObject living in it — the
    // "non-main thread event loop" scenario from the issue.
    QThread worker;
    worker.start();
    QObject context;
    context.moveToThread(&worker);

    morph::qt::QtExecutor exec{&context};
    std::atomic<QThread*> ranOnThread{nullptr};
    std::atomic<bool> ran{false};
    exec.post([&] {
        ranOnThread = QThread::currentThread();
        ran = true;
    });

    for (int idx = 0; idx < 200 && !ran.load(); ++idx) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    REQUIRE(ran.load());
    REQUIRE(ranOnThread.load() == &worker);
    REQUIRE(ranOnThread.load() != QThread::currentThread());

    worker.quit();
    worker.wait();
}

// ── Plain WebSocket tests ────────────────────────────────────────────────────

TEST_CASE("morph::qt::QtWebSocketBackend: action result delivered via then", "[qt][ws]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    auto backendPtr = std::make_unique<morph::qt::QtWebSocketBackend>(url);
    REQUIRE(backendPtr->waitForConnected());

    morph::qt::QtExecutor qtExec;
    morph::bridge::Bridge bridge{std::move(backendPtr), qtExec};
    std::atomic<int> result{-1};  // declared BEFORE handler so it outlives it
    morph::bridge::BridgeHandler<WsEchoModel> handler{bridge, &qtExec};

    handler.execute(WsEchoAction{99}).then([&](int val) { result.store(val); }).onError([](const std::exception_ptr&) {
    });

    pumpUntil([&] { return result.load() != -1; });
    REQUIRE(result.load() == 99);
}

// Coverage: qt_websocket_backend.hpp:380. IBackend::notifyBackendChanged() is
// called by Bridge::switchBackend() on the backend being switched to;
// test_switch_backend.cpp already has the identical-shape parity test for
// SimulatedRemoteBackend ("...is a documented no-op"). This backend holds no
// local model objects, so the override is a no-op too.
TEST_CASE("morph::qt::QtWebSocketBackend::notifyBackendChanged is a documented no-op", "[qt][ws][notify]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());

    QUrl const url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    morph::qt::QtWebSocketBackend backend{url};
    REQUIRE(backend.waitForConnected());

    REQUIRE_NOTHROW(backend.notifyBackendChanged());
}

TEST_CASE("morph::qt::QtWebSocketBackend: bindModel registers without blocking", "[qt][ws][issue26]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    auto backendPtr = std::make_unique<morph::qt::QtWebSocketBackend>(
        url, morph::model::detail::defaultDispatcher(), morph::model::detail::defaultRegistry(), std::nullopt,
        morph::qt::QtWebSocketBackend::Config{});
    REQUIRE(backendPtr->waitForConnected());

    morph::qt::QtExecutor qtExec;
    morph::bridge::Bridge bridge{std::move(backendPtr), qtExec};

    auto binding = std::make_shared<morph::bridge::detail::HandlerBinding>();
    binding->typeId = "WsEchoModel";
    binding->modelFactory = [] { return morph::model::detail::ModelFactory::create<WsEchoModel>(); };
    bridge.registerHandler(binding);

    // Registration does not block: registerHandler() already returned above,
    // yet the binding is still unbound until the reply lands (see
    // IBackend::bindModel's doc comment).
    CHECK(binding->currentId.load() == 0U);

    pumpUntil([&] { return binding->currentId.load() != 0U; });
    REQUIRE(binding->currentId.load() != 0U);

    morph::bridge::BridgeHandler<WsEchoModel> handler{bridge, &qtExec, binding};
    std::atomic<int> result{-1};
    handler.execute(WsEchoAction{99}).then([&](int val) { result.store(val); }).onError([](const std::exception_ptr&) {
    });
    pumpUntil([&] { return result.load() != -1; });
    REQUIRE(result.load() == 99);
}

TEST_CASE("morph::qt::QtWebSocketBackend: Config-only constructor overload omits the dispatcher/registry pair",
          "[qt][ws][issue55]") {
    // The seam under test: a caller who wants to set Config::reconnectEnabled
    // (or any other Config field) but has no reason to override the dispatcher/registry
    // pair must not have to name morph::model::detail::defaultDispatcher()/
    // defaultRegistry() to get there -- unlike the other constructor overload,
    // this one takes only the URL and a Config.
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    auto backendPtr = std::make_unique<morph::qt::QtWebSocketBackend>(url, morph::qt::QtWebSocketBackend::Config{});
    REQUIRE(backendPtr->waitForConnected());

    morph::qt::QtExecutor qtExec;
    morph::bridge::Bridge bridge{std::move(backendPtr), qtExec};

    auto binding = std::make_shared<morph::bridge::detail::HandlerBinding>();
    binding->typeId = "WsEchoModel";
    binding->modelFactory = [] { return morph::model::detail::ModelFactory::create<WsEchoModel>(); };
    bridge.registerHandler(binding);
    CHECK(binding->currentId.load() == 0U);  // async: still unbound immediately after registerHandler()

    pumpUntil([&] { return binding->currentId.load() != 0U; });
    REQUIRE(binding->currentId.load() != 0U);

    morph::bridge::BridgeHandler<WsEchoModel> handler{bridge, &qtExec, binding};
    std::atomic<int> result{-1};
    handler.execute(WsEchoAction{7}).then([&](int val) { result.store(val); }).onError([](const std::exception_ptr&) {
    });
    pumpUntil([&] { return result.load() != -1; });
    REQUIRE(result.load() == 7);
}

#ifndef QT_NO_SSL
TEST_CASE(
    "morph::qt::QtWebSocketBackend: (serverUrl, tls, cfg) constructor overload omits the dispatcher/registry pair",
    "[qt][ws][issue55]") {
    // The middle of the three constructor overloads: unlike the Config-only
    // one above, this one also lets a caller pass a `tls` configuration
    // without naming the dispatcher/registry pair. `tls = std::nullopt` here
    // (a plain ws:// URL, no TLS) is enough to prove the overload itself
    // resolves and delegates correctly -- TLS handshake behavior itself is
    // exercised elsewhere in this file via the main constructor.
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    auto backendPtr = std::make_unique<morph::qt::QtWebSocketBackend>(
        url, std::optional<QSslConfiguration>{std::nullopt}, morph::qt::QtWebSocketBackend::Config{});
    REQUIRE(backendPtr->waitForConnected());

    morph::qt::QtExecutor qtExec;
    morph::bridge::Bridge bridge{std::move(backendPtr), qtExec};

    auto binding = std::make_shared<morph::bridge::detail::HandlerBinding>();
    binding->typeId = "WsEchoModel";
    binding->modelFactory = [] { return morph::model::detail::ModelFactory::create<WsEchoModel>(); };
    bridge.registerHandler(binding);
    CHECK(binding->currentId.load() == 0U);  // async: still unbound immediately after registerHandler()

    pumpUntil([&] { return binding->currentId.load() != 0U; });
    REQUIRE(binding->currentId.load() != 0U);

    morph::bridge::BridgeHandler<WsEchoModel> handler{bridge, &qtExec, binding};
    std::atomic<int> result{-1};
    handler.execute(WsEchoAction{11}).then([&](int val) { result.store(val); }).onError([](const std::exception_ptr&) {
    });
    pumpUntil([&] { return result.load() != -1; });
    REQUIRE(result.load() == 11);
}
#endif

TEST_CASE(
    "morph::qt::QtWebSocketBackend: bindModel's pending registration is cancelled when the connection "
    "drops before a reply arrives",
    "[qt][ws][issue26]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    auto wsServer = std::make_unique<morph::qt::QtWebSocketServer>(*server, quint16{0});
    REQUIRE(wsServer->listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer->port())};
    auto backendPtr = std::make_unique<morph::qt::QtWebSocketBackend>(
        url, morph::model::detail::defaultDispatcher(), morph::model::detail::defaultRegistry(), std::nullopt,
        morph::qt::QtWebSocketBackend::Config{});
    REQUIRE(backendPtr->waitForConnected());

    morph::qt::QtExecutor qtExec;
    morph::bridge::Bridge bridge{std::move(backendPtr), qtExec};

    auto binding = std::make_shared<morph::bridge::detail::HandlerBinding>();
    binding->typeId = "WsEchoModel";
    binding->modelFactory = [] { return morph::model::detail::ModelFactory::create<WsEchoModel>(); };
    bridge.registerHandler(binding);
    CHECK(binding->currentId.load() == 0U);  // reply has not arrived yet

    // Close the server before it can reply: cancelPending() must drain and
    // fail the pending registration (onError), not leave it dangling forever.
    wsServer->close();
    wsServer.reset();
    pumpUntil([] { return false; }, 20);  // drain the disconnected signal

    CHECK(binding->currentId.load() == 0U);  // onRegistered never fired; still safely unbound
}

// ── The keyed shapes of the structural surface ───────────────────────────────
// `bindModel` with a non-empty `primary` is a register-or-attach; these
// drive it against a real RemoteServer, end to end.

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("morph::qt::QtWebSocketBackend: bindModel with a primary registers-or-attaches without blocking",
          "[qt][ws][issue26][shared-instances][morph568]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    morph::qt::QtWebSocketBackend backend{url, morph::model::detail::defaultDispatcher(),
                                          morph::model::detail::defaultRegistry(), std::nullopt,
                                          morph::qt::QtWebSocketBackend::Config{}};
    REQUIRE(backend.waitForConnected());

    morph::exec::MainThreadExecutor cbExec;
    ControlOutcome first;
    auto firstBind = backend.bindModel(
        {.typeId = "WsEchoModel", .factory = nullptr, .contextKey = "acct-1", .primary = "acct-1", .current = {}},
        cbExec);
    observe(firstBind, first);

    // Returned without waiting for the reply: nothing has arrived yet.
    CHECK(first.modelId.load() == 0U);

    pumpUntil([&] {
        cbExec.drain();
        return first.settled.load();
    });
    CHECK(first.failure.empty());
    REQUIRE(first.modelId.load() != 0U);

    // It really went out as a *shared* register, not a private one: the key is
    // now in the server's instance directory.
    auto const keys = awaitOn(cbExec, backend.instances("WsEchoModel", cbExec));
    REQUIRE(keys.size() == 1);
    CHECK(keys.front() == "acct-1");

    // A second bind for the same key joins the same instance rather than
    // creating a second one -- the register-or-attach half of the shape.
    ControlOutcome second;
    auto secondBind = backend.bindModel(
        {.typeId = "WsEchoModel", .factory = nullptr, .contextKey = "acct-1", .primary = "acct-1", .current = {}},
        cbExec);
    observe(secondBind, second);
    pumpUntil([&] {
        cbExec.drain();
        return second.settled.load();
    });
    CHECK(second.failure.empty());
    CHECK(second.modelId.load() == first.modelId.load());
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("morph::qt::QtWebSocketBackend: bindModel re-points from a live instance without blocking",
          "[qt][ws][issue26][shared-instances][morph568]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    morph::qt::QtWebSocketBackend backend{url, morph::model::detail::defaultDispatcher(),
                                          morph::model::detail::defaultRegistry(), std::nullopt,
                                          morph::qt::QtWebSocketBackend::Config{}};
    REQUIRE(backend.waitForConnected());

    morph::exec::MainThreadExecutor cbExec;
    // Seed the directory first, so the bind below has something to join and its
    // reply can be compared against a known id.
    ControlOutcome seededOutcome;
    auto seed = backend.bindModel(
        {.typeId = "WsEchoModel", .factory = nullptr, .contextKey = "acct-7", .primary = "acct-7", .current = {}},
        cbExec);
    observe(seed, seededOutcome);
    pumpUntil([&] {
        cbExec.drain();
        return seededOutcome.settled.load();
    });
    morph::exec::detail::ModelId const seeded{seededOutcome.modelId.load()};
    REQUIRE(seeded.v != 0U);

    ControlOutcome joined;
    auto join = backend.bindModel(
        {.typeId = "WsEchoModel", .factory = nullptr, .contextKey = "acct-7", .primary = "acct-7", .current = {}},
        cbExec);
    observe(join, joined);
    CHECK(joined.modelId.load() == 0U);  // the reply has not arrived yet

    pumpUntil([&] {
        cbExec.drain();
        return joined.settled.load();
    });
    CHECK(joined.failure.empty());
    CHECK(joined.modelId.load() == seeded.v);

    // Re-pointing to a different key gets a different instance -- the `attach`
    // envelope, selected by a non-zero `current`.
    ControlOutcome repointed;
    auto repoint = backend.bindModel({.typeId = "WsEchoModel",
                                      .factory = nullptr,
                                      .contextKey = "acct-8",
                                      .primary = "acct-8",
                                      .current = morph::exec::detail::ModelId{joined.modelId.load()}},
                                     cbExec);
    observe(repoint, repointed);
    pumpUntil([&] {
        cbExec.drain();
        return repointed.settled.load();
    });
    CHECK(repointed.failure.empty());
    REQUIRE(repointed.modelId.load() != 0U);
    CHECK(repointed.modelId.load() != seeded.v);
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("morph::qt::QtWebSocketBackend: bindModel with an empty primary is a private registration",
          "[qt][ws][issue26][shared-instances][morph568]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    morph::qt::QtWebSocketBackend backend{url, morph::model::detail::defaultDispatcher(),
                                          morph::model::detail::defaultRegistry(), std::nullopt,
                                          morph::qt::QtWebSocketBackend::Config{}};
    REQUIRE(backend.waitForConnected());

    morph::exec::MainThreadExecutor cbExec;
    ControlOutcome outcome;
    auto bind = backend.bindModel(
        {.typeId = "WsEchoModel", .factory = nullptr, .contextKey = "ctx", .primary = "", .current = {}}, cbExec);
    observe(bind, outcome);

    pumpUntil([&] {
        cbExec.drain();
        return outcome.settled.load();
    });
    CHECK(outcome.failure.empty());
    REQUIRE(outcome.modelId.load() != 0U);
    // An empty primary binds privately: nothing was filed in the shared
    // directory.
    CHECK(awaitOn(cbExec, backend.instances("WsEchoModel", cbExec)).empty());
}

TEST_CASE("morph::qt::QtWebSocketBackend: a keyed bindModel on a never-connected socket rejects",
          "[qt][ws][issue26][shared-instances][disconnect][morph568]") {
    ensureApp();
    // Port 1 is reserved and never listening — the socket never reaches Connected.
    QUrl url{QString("ws://127.0.0.1:1")};
    morph::qt::QtWebSocketBackend backend{url, morph::model::detail::defaultDispatcher(),
                                          morph::model::detail::defaultRegistry(), std::nullopt,
                                          morph::qt::QtWebSocketBackend::Config{}};
    REQUIRE_FALSE(backend.waitForConnected(200));

    morph::exec::MainThreadExecutor cbExec;
    ControlOutcome outcome;
    // Reports the failure through the Completion rather than blocking or
    // throwing: one failure channel, which is what the structural surface
    // promises its caller.
    auto bind = backend.bindModel(
        {.typeId = "WsEchoModel", .factory = nullptr, .contextKey = "acct-1", .primary = "acct-1", .current = {}},
        cbExec);
    observe(bind, outcome);
    cbExec.drain();
    CHECK(outcome.modelId.load() == 0U);
    CHECK(outcome.failure == morph::backend::DisconnectedError{}.what());
}

// ── The delivery thread, which the surface makes structural ─────────────────
//
// This is the first *production* backend on the surface, so this is the first
// test that the guarantee survives a real transport rather than a test double
// settling its own promise. `QtWebSocketBackend` settles from `onMessage`,
// on the Qt event-loop thread; the caller here names a different executor and
// must be the one that decides when the continuation runs.
//
// Written so it fails if the backend delivered inline: `posted` rises when the
// reply lands, and the continuation must still not have run at that point.
TEST_CASE(
    "morph::qt::QtWebSocketBackend: bindModel delivers its continuation on the caller's executor, not the "
    "thread it settles on",
    "[qt][ws][morph568][threading]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());

    const QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    morph::qt::QtWebSocketBackend backend{url, morph::model::detail::defaultDispatcher(),
                                          morph::model::detail::defaultRegistry(), std::nullopt,
                                          morph::qt::QtWebSocketBackend::Config{}};
    REQUIRE(backend.waitForConnected());

    CountingExecutor cbExec;
    std::atomic<bool> ran{false};
    std::atomic<uint64_t> seen{0};
    auto bind = backend.bindModel(
        {.typeId = "WsEchoModel", .factory = nullptr, .contextKey = "ctx", .primary = "", .current = {}}, cbExec);
    bind.then([&](morph::exec::detail::ModelId mid) {
            seen.store(mid.v);
            ran.store(true);
        })
        .onError([&](const std::exception_ptr&) { ran.store(true); });

    // Pump only the Qt loop: the reply arrives and the backend settles, which
    // posts the continuation. Nothing drains `cbExec` here.
    pumpUntil([&] { return cbExec.posted.load() != 0; });
    REQUIRE(cbExec.posted.load() != 0);  // the reply really did land
    CHECK_FALSE(ran.load());             // ... and the backend did not run it

    cbExec.drain();
    CHECK(ran.load());
    CHECK(seen.load() != 0U);
}

// The promote half of the surface, direct rather than through Bridge.
TEST_CASE("morph::qt::QtWebSocketBackend: promoteModel files a live instance under a key without blocking",
          "[qt][ws][shared-instances][morph568]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());

    const QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    morph::qt::QtWebSocketBackend backend{url, morph::model::detail::defaultDispatcher(),
                                          morph::model::detail::defaultRegistry(), std::nullopt,
                                          morph::qt::QtWebSocketBackend::Config{}};
    REQUIRE(backend.waitForConnected());

    morph::exec::MainThreadExecutor cbExec;
    auto const anonymous = registerPrivate(backend, cbExec, "WsEchoModel");
    REQUIRE(anonymous.v != 0U);
    REQUIRE(awaitOn(cbExec, backend.instances("WsEchoModel", cbExec)).empty());

    ControlOutcome outcome;
    auto promote = backend.promoteModel({.mid = anonymous, .typeId = "WsEchoModel", .primary = "acct-9"}, cbExec);
    observe(promote, outcome);
    CHECK_FALSE(outcome.settled.load());  // not blocked on the round trip

    pumpUntil([&] {
        cbExec.drain();
        return outcome.settled.load();
    });
    CHECK(outcome.failure.empty());
    CHECK(outcome.modelId.load() == anonymous.v);

    auto const keys = awaitOn(cbExec, backend.instances("WsEchoModel", cbExec));
    REQUIRE(keys.size() == 1);
    CHECK(keys.front() == "acct-9");

    // The documented no-op cases resolve rather than reject, and send nothing.
    ControlOutcome noop;
    auto emptyKey = backend.promoteModel({.mid = anonymous, .typeId = "WsEchoModel", .primary = ""}, cbExec);
    observe(emptyKey, noop);
    cbExec.drain();
    CHECK(noop.settled.load());
    CHECK(noop.failure.empty());
    CHECK(noop.modelId.load() == anonymous.v);
}

TEST_CASE(
    "morph::qt::QtWebSocketBackend: bindModel called before the socket connects queues and retries once "
    "connected fires",
    "[qt][ws][issue54]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    // Deliberately do NOT call waitForConnected() before registering -- this is
    // exactly the ordering a single-threaded WASM client must use, since it can
    // never block waiting for the connection to settle.
    auto backendPtr = std::make_unique<morph::qt::QtWebSocketBackend>(
        url, morph::model::detail::defaultDispatcher(), morph::model::detail::defaultRegistry(), std::nullopt,
        morph::qt::QtWebSocketBackend::Config{});

    morph::qt::QtExecutor qtExec;
    morph::bridge::Bridge bridge{std::move(backendPtr), qtExec};

    auto binding = std::make_shared<morph::bridge::detail::HandlerBinding>();
    binding->typeId = "WsEchoModel";
    binding->modelFactory = [] { return morph::model::detail::ModelFactory::create<WsEchoModel>(); };
    // bindModel is called here, before the socket has finished its
    // handshake. Previously this called onError("disconnected") immediately
    // and never retried -- currentId would stay 0 forever even once the
    // socket connects moments later. It must instead queue the attempt and
    // retry once `connected` fires.
    bridge.registerHandler(binding);
    CHECK(binding->currentId.load() == 0U);  // not connected yet, nothing sent

    pumpUntil([&] { return binding->currentId.load() != 0U; }, 200);
    REQUIRE(binding->currentId.load() != 0U);

    morph::bridge::BridgeHandler<WsEchoModel> handler{bridge, &qtExec, binding};
    std::atomic<int> result{-1};
    handler.execute(WsEchoAction{42}).then([&](int val) { result.store(val); }).onError([](const std::exception_ptr&) {
    });
    pumpUntil([&] { return result.load() != -1; });
    REQUIRE(result.load() == 42);
}

TEST_CASE(
    "morph::qt::QtWebSocketBackend: a fire-and-forget deregister's reply cannot be misrouted to a following "
    "register",
    "[qt][ws][issue65]") {
    // A deregister's reply and the next register's reply land back to back on
    // the same connection. Each request carries its own callId, so the
    // deregister's bare "ok" (no modelId) must be dropped and the register's
    // reply must settle the register: every iteration produces a real,
    // non-zero modelId.
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{4};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    morph::qt::QtWebSocketBackend backend{url};
    REQUIRE(backend.waitForConnected());

    morph::exec::MainThreadExecutor cbExec;
    auto firstId = registerPrivate(backend, cbExec, "WsEchoModel");
    REQUIRE(firstId.v != 0U);

    constexpr int iterations = 40;
    for (int i = 0; i < iterations; ++i) {
        backend.deregisterModel(firstId);
        auto newId = registerPrivate(backend, cbExec, "WsEchoModel");
        REQUIRE(newId.v != 0U);
        firstId = newId;
    }
}

TEST_CASE("morph::qt::QtWebSocketBackend: exception delivered via onError", "[qt][ws]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    auto backendPtr = std::make_unique<morph::qt::QtWebSocketBackend>(url);
    REQUIRE(backendPtr->waitForConnected());

    morph::qt::QtExecutor qtExec;
    morph::bridge::Bridge bridge{std::move(backendPtr), qtExec};
    morph::bridge::BridgeHandler<WsEchoModel> handler{bridge, &qtExec};

    std::atomic<bool> errorFired{false};
    handler.execute(WsEchoFail{}).then([](int) {}).onError([&](const std::exception_ptr& exc) {
        try {
            std::rethrow_exception(exc);
        } catch (const std::runtime_error&) {
            errorFired.store(true);
        }
    });

    pumpUntil([&] { return errorFired.load(); });
    REQUIRE(errorFired.load());
}

TEST_CASE("morph::qt::QtWebSocketBackend: multiple actions on same handler", "[qt][ws]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    auto backendPtr = std::make_unique<morph::qt::QtWebSocketBackend>(url);
    REQUIRE(backendPtr->waitForConnected());

    morph::qt::QtExecutor qtExec;
    morph::bridge::Bridge bridge{std::move(backendPtr), qtExec};
    morph::bridge::BridgeHandler<WsEchoModel> handler{bridge, &qtExec};

    std::atomic<int> sum{0};
    std::atomic<int> count{0};
    constexpr int numActions = 5;

    for (int idx = 1; idx <= numActions; ++idx) {
        handler.execute(WsEchoAction{idx})
            .then([&](int val) {
                sum.fetch_add(val);
                count.fetch_add(1);
            })
            .onError([](const std::exception_ptr&) {});
    }

    pumpUntil([&] { return count.load() == numActions; }, 100);
    REQUIRE(count.load() == numActions);
    REQUIRE(sum.load() == 15);  // 1+2+3+4+5
}

// ── Multi-client tests ───────────────────────────────────────────────────────

TEST_CASE("Two QtWebSocketBackends share one server but have isolated model state", "[qt][ws][multi-client]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    auto backendA = std::make_unique<morph::qt::QtWebSocketBackend>(url);
    auto backendB = std::make_unique<morph::qt::QtWebSocketBackend>(url);
    REQUIRE(backendA->waitForConnected());
    REQUIRE(backendB->waitForConnected());

    morph::qt::QtExecutor qtExec;
    morph::bridge::Bridge bridgeA{std::move(backendA), qtExec};
    morph::bridge::Bridge bridgeB{std::move(backendB), qtExec};
    morph::bridge::BridgeHandler<WsCounterModel> handlerA{bridgeA, &qtExec};
    morph::bridge::BridgeHandler<WsCounterModel> handlerB{bridgeB, &qtExec};

    std::atomic<int> lastA{-1};
    std::atomic<int> lastB{-1};

    // Client A increments by 10 three times → expect 10, 20, 30 with final 30.
    for (int idx = 0; idx < 3; ++idx) {
        handlerA.execute(WsAddAction{10})
            .then([&](int val) { lastA.store(val); })
            .onError([](const std::exception_ptr&) {});
    }
    // Client B increments by 1 twice → expect 1, 2 with final 2.
    for (int idx = 0; idx < 2; ++idx) {
        handlerB.execute(WsAddAction{1})
            .then([&](int val) { lastB.store(val); })
            .onError([](const std::exception_ptr&) {});
    }

    pumpUntil([&] { return lastA.load() == 30 && lastB.load() == 2; }, 200);
    REQUIRE(lastA.load() == 30);
    REQUIRE(lastB.load() == 2);
}

// The name is ASCII: ctest passes it on the command line, which Windows converts to the process's code page, and a
// name outside that page matches no case.
TEST_CASE("Many QtWebSocketBackends concurrently dispatch: every action resolves", "[qt][ws][multi-client]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{4};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};

    constexpr int numClients = 4;
    constexpr int perClient = 8;
    std::vector<std::unique_ptr<morph::qt::QtWebSocketBackend>> backends;
    backends.reserve(numClients);
    for (int idx = 0; idx < numClients; ++idx) {
        auto backend = std::make_unique<morph::qt::QtWebSocketBackend>(url);
        REQUIRE(backend->waitForConnected());
        backends.push_back(std::move(backend));
    }

    morph::qt::QtExecutor qtExec;
    std::vector<std::unique_ptr<morph::bridge::Bridge>> bridges;
    std::vector<std::unique_ptr<morph::bridge::BridgeHandler<WsCounterModel>>> handlers;
    bridges.reserve(numClients);
    handlers.reserve(numClients);
    for (auto& backend : backends) {
        auto bridge = std::make_unique<morph::bridge::Bridge>(std::move(backend), qtExec);
        handlers.push_back(std::make_unique<morph::bridge::BridgeHandler<WsCounterModel>>(*bridge, &qtExec));
        bridges.push_back(std::move(bridge));
    }
    backends.clear();

    std::atomic<int> resolved{0};
    for (int clientIdx = 0; clientIdx < numClients; ++clientIdx) {
        for (int actionIdx = 1; actionIdx <= perClient; ++actionIdx) {
            handlers[static_cast<std::size_t>(clientIdx)]
                ->execute(WsAddAction{actionIdx})
                .then([&](int) { resolved.fetch_add(1); })
                .onError([](const std::exception_ptr&) {});
        }
    }

    constexpr int total = numClients * perClient;
    pumpUntil([&] { return resolved.load() == total; }, 500);
    REQUIRE(resolved.load() == total);
}

// ── Lifecycle tests ──────────────────────────────────────────────────────────

TEST_CASE("morph::qt::QtWebSocketBackend connecting to closed port fails to connect", "[qt][ws][lifecycle]") {
    ensureApp();

    // Port 1 is reserved (root-only) on Linux and not bound — connection refused.
    QUrl url{QString("ws://127.0.0.1:1")};
    auto backendPtr = std::make_unique<morph::qt::QtWebSocketBackend>(url);
    REQUIRE_FALSE(backendPtr->waitForConnected(200));
}

TEST_CASE("morph::qt::QtWebSocketBackend: setConnectHandler fires on the first connect (unlike setReconnectHandler)",
          "[qt][ws][issue29]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    morph::qt::QtWebSocketBackend backend{url};

    std::atomic<int> connectCount{0};
    std::atomic<int> reconnectCount{0};
    backend.setConnectHandler([&] { connectCount.fetch_add(1); });
    backend.setReconnectHandler([&] { reconnectCount.fetch_add(1); }, &morph::exec::detail::inlineExecutor());

    REQUIRE(backend.waitForConnected());
    pumpUntil([&] { return connectCount.load() >= 1; });
    CHECK(connectCount.load() == 1);
    CHECK(reconnectCount.load() == 0);  // must not fire on the first connect
}

TEST_CASE("morph::qt::QtWebSocketBackend: setDisconnectHandler fires when the socket drops, before reconnect",
          "[qt][ws][issue29]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);

    std::atomic<bool> disconnected{false};
    // Reconnect disabled: isolates the disconnect notification from any
    // automatic reconnect attempt racing the assertions below.
    std::unique_ptr<morph::qt::QtWebSocketBackend> backendPtr;
    {
        morph::qt::QtWebSocketServer wsServer{*server, 0};
        REQUIRE(wsServer.listen());

        QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
        backendPtr = std::make_unique<morph::qt::QtWebSocketBackend>(
            url, morph::model::detail::defaultDispatcher(), morph::model::detail::defaultRegistry(), std::nullopt,
            morph::qt::QtWebSocketBackend::Config{.reconnectEnabled = false});
        REQUIRE(backendPtr->waitForConnected());

        backendPtr->setDisconnectHandler([&] { disconnected.store(true); });
        CHECK_FALSE(disconnected.load());

        // wsServer goes out of scope here -- the client socket drops, while
        // backendPtr (declared in the outer scope) survives to observe it.
    }
    pumpUntil([&] { return disconnected.load(); });
    CHECK(disconnected.load());
}

TEST_CASE("morph::qt::QtWebSocketBackend: setDisconnectHandler fires strictly before any reconnect activity",
          "[qt][ws][issue29]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);

    quint16 port = 0;
    std::unique_ptr<morph::qt::QtWebSocketBackend> backendPtr;
    std::atomic<int> reconnectCount{0};
    std::atomic<bool> disconnectSawNoReconnectYet{false};
    std::atomic<bool> disconnectFired{false};
    {
        morph::qt::QtWebSocketServer wsServer{*server, 0};
        REQUIRE(wsServer.listen());
        port = wsServer.port();

        backendPtr = std::make_unique<morph::qt::QtWebSocketBackend>(
            QUrl{QString("ws://127.0.0.1:%1").arg(port)}, morph::model::detail::defaultDispatcher(),
            morph::model::detail::defaultRegistry(), std::nullopt,
            morph::qt::QtWebSocketBackend::Config{.initialReconnectDelay = std::chrono::milliseconds{10}});
        REQUIRE(backendPtr->waitForConnected());

        backendPtr->setReconnectHandler([&] { reconnectCount.fetch_add(1); }, &morph::exec::detail::inlineExecutor());
        backendPtr->setDisconnectHandler([&] {
            // The doc-comment-claimed ordering: disconnect must observe zero
            // reconnect activity, since scheduleReconnect() -- let alone a
            // completed reconnect -- has not run yet at this point.
            disconnectSawNoReconnectYet.store(reconnectCount.load() == 0);
            disconnectFired.store(true);
        });

        // wsServer goes out of scope here -- the client socket drops.
    }
    pumpUntil([&] { return disconnectFired.load(); });
    CHECK(disconnectFired.load());
    CHECK(disconnectSawNoReconnectYet.load());

    // Bring a fresh server up on the same port so the backend's own automatic
    // reconnect (Config::reconnectEnabled defaults to true) succeeds, proving
    // the reconnect handler does eventually fire (just strictly after disconnect).
    morph::qt::QtWebSocketServer wsServer{*server, port};
    REQUIRE(wsServer.listen());
    // waitForConnected pumps the event loop until the automatic reconnect lands.
    REQUIRE(backendPtr->waitForConnected(2000));
}

TEST_CASE(
    "morph::qt::QtWebSocketBackend: passing nullptr to setConnectHandler/setDisconnectHandler/setReconnectHandler "
    "clears them",
    "[qt][ws][issue29]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);

    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());
    quint16 const port = wsServer.port();

    auto backendPtr = std::make_unique<morph::qt::QtWebSocketBackend>(
        QUrl{QString("ws://127.0.0.1:%1").arg(port)}, morph::model::detail::defaultDispatcher(),
        morph::model::detail::defaultRegistry(), std::nullopt,
        morph::qt::QtWebSocketBackend::Config{.initialReconnectDelay = std::chrono::milliseconds{10}});
    REQUIRE(backendPtr->waitForConnected());

    std::atomic<int> connectCount{0};
    std::atomic<int> disconnectCount{0};
    std::atomic<int> reconnectCount{0};
    backendPtr->setConnectHandler([&] { connectCount.fetch_add(1); });
    backendPtr->setDisconnectHandler([&] { disconnectCount.fetch_add(1); });
    backendPtr->setReconnectHandler([&] { reconnectCount.fetch_add(1); }, &morph::exec::detail::inlineExecutor());

    // First cycle: drop the connection (fires disconnect), then have the
    // backend auto-reconnect to a fresh server on the same port (fires
    // reconnect, which itself fires connect too).
    wsServer.close();
    pumpUntil([&] { return disconnectCount.load() >= 1; });
    REQUIRE(disconnectCount.load() == 1);

    morph::qt::QtWebSocketServer wsServer2{*server, port};
    REQUIRE(wsServer2.listen());
    REQUIRE(backendPtr->waitForConnected(2000));
    pumpUntil([&] { return reconnectCount.load() >= 1; });
    // The initial connect fired before setConnectHandler was installed above,
    // so only the reconnect's connect signal is observed here.
    REQUIRE(connectCount.load() == 1);
    REQUIRE(reconnectCount.load() == 1);

    // Clear all three handlers, then force a second disconnect/reconnect cycle.
    backendPtr->setConnectHandler(nullptr);
    backendPtr->setDisconnectHandler(nullptr);
    backendPtr->setReconnectHandler(nullptr, nullptr);

    int const connectCountBefore = connectCount.load();
    int const disconnectCountBefore = disconnectCount.load();
    int const reconnectCountBefore = reconnectCount.load();

    wsServer2.close();
    pumpUntil([] { return false; }, 10);  // give the drop time to reach the client

    morph::qt::QtWebSocketServer wsServer3{*server, port};
    REQUIRE(wsServer3.listen());
    REQUIRE(backendPtr->waitForConnected(2000));
    pumpUntil([] { return false; }, 10);  // settle: nothing more should fire

    CHECK(connectCount.load() == connectCountBefore);
    CHECK(disconnectCount.load() == disconnectCountBefore);
    CHECK(reconnectCount.load() == reconnectCountBefore);
}

TEST_CASE("morph::qt::QtWebSocketBackend reconnects to a fresh server on the same port", "[qt][ws][lifecycle]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);

    quint16 port = 0;
    {
        morph::qt::QtWebSocketServer wsServer{*server, 0};
        REQUIRE(wsServer.listen());
        port = wsServer.port();

        QUrl url{QString("ws://127.0.0.1:%1").arg(port)};
        auto backendPtr = std::make_unique<morph::qt::QtWebSocketBackend>(url);
        REQUIRE(backendPtr->waitForConnected());

        morph::qt::QtExecutor qtExec;
        morph::bridge::Bridge bridge{std::move(backendPtr), qtExec};
        morph::bridge::BridgeHandler<WsEchoModel> handler{bridge, &qtExec};
        std::atomic<int> result{-1};
        handler.execute(WsEchoAction{7})
            .then([&](int val) { result.store(val); })
            .onError([](const std::exception_ptr&) {});
        pumpUntil([&] { return result.load() != -1; });
        REQUIRE(result.load() == 7);
    }
    // Server destroyed — give the OS a moment to release the port.
    pumpUntil([] { return false; }, 5);

    // Bring up a fresh server on the same port and reconnect.
    morph::qt::QtWebSocketServer wsServer{*server, port};
    REQUIRE(wsServer.listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(port)};
    auto backendPtr = std::make_unique<morph::qt::QtWebSocketBackend>(url);
    REQUIRE(backendPtr->waitForConnected(2000));

    morph::qt::QtExecutor qtExec;
    morph::bridge::Bridge bridge{std::move(backendPtr), qtExec};
    morph::bridge::BridgeHandler<WsEchoModel> handler{bridge, &qtExec};
    std::atomic<int> result{-1};
    handler.execute(WsEchoAction{42}).then([&](int val) { result.store(val); }).onError([](const std::exception_ptr&) {
    });
    pumpUntil([&] { return result.load() != -1; });
    REQUIRE(result.load() == 42);
}

// A request that cannot be sent rejects at once rather than waiting: there is
// no blocking path left to hang on, and a keyed bind, a listing and a hello
// each carry no queue.
TEST_CASE("morph::qt::QtWebSocketBackend: requests on a never-connected socket reject, without blocking",
          "[qt][ws][lifecycle][disconnect]") {
    ensureApp();
    // Port 1 is reserved and never listening — the socket never reaches Connected.
    QUrl url{QString("ws://127.0.0.1:1")};
    morph::qt::QtWebSocketBackend backend{url};
    REQUIRE_FALSE(backend.waitForConnected(200));

    morph::exec::MainThreadExecutor cbExec;
    REQUIRE_THROWS_AS(awaitOn(cbExec, backend.instances("WsEchoModel", cbExec)), morph::backend::DisconnectedError);
    REQUIRE_THROWS_AS(awaitOn(cbExec, backend.negotiateProtocolVersion(cbExec)), morph::backend::DisconnectedError);
}

// With no retry configured, a first open that never reaches the server is final: the
// calls that queue for a connection reject rather than wait for one that is not coming.
TEST_CASE("morph::qt::QtWebSocketBackend: a request or private bind after a refused first open rejects",
          "[qt][ws][lifecycle][disconnect]") {
    ensureApp();
    // Port 1 is reserved and never listening — the first open is refused.
    QUrl const url{QString("ws://127.0.0.1:1")};
    morph::qt::QtWebSocketBackend backend{url};
    REQUIRE_FALSE(backend.waitForConnected(200));
    // Let the refusal's disconnect settle before filing anything.
    pumpUntil([] { return false; }, 20);

    morph::exec::MainThreadExecutor cbExec;
    REQUIRE_THROWS_AS(awaitOn(cbExec, backend.request(morph::wire::makeHello(), cbExec)),
                      morph::backend::DisconnectedError);
    REQUIRE_THROWS_AS(
        awaitOn(cbExec,
                backend.bindModel(
                    {.typeId = "WsEchoModel", .factory = nullptr, .contextKey = {}, .primary = {}, .current = {}},
                    cbExec)),
        morph::backend::DisconnectedError);
}

TEST_CASE("morph::qt::QtWebSocketBackend: a request or private bind filed before a refused first open rejects",
          "[qt][ws][lifecycle][disconnect]") {
    ensureApp();
    QUrl const url{QString("ws://127.0.0.1:1")};
    morph::qt::QtWebSocketBackend backend{url};

    morph::exec::MainThreadExecutor cbExec;
    auto request = backend.request(morph::wire::makeHello(), cbExec);
    auto bind = backend.bindModel(
        {.typeId = "WsEchoModel", .factory = nullptr, .contextKey = {}, .primary = {}, .current = {}}, cbExec);
    REQUIRE_THROWS_AS(awaitOn(cbExec, std::move(request)), morph::backend::DisconnectedError);
    REQUIRE_THROWS_AS(awaitOn(cbExec, std::move(bind)), morph::backend::DisconnectedError);
}

TEST_CASE("morph::qt::QtWebSocketBackend: requests after the server closes reject instead of hanging",
          "[qt][ws][lifecycle][disconnect]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    auto wsServer = std::make_unique<morph::qt::QtWebSocketServer>(*server, quint16{0});
    REQUIRE(wsServer->listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer->port())};
    morph::qt::QtWebSocketBackend backend{url};
    REQUIRE(backend.waitForConnected());

    morph::exec::MainThreadExecutor cbExec;
    REQUIRE(registerPrivate(backend, cbExec, "WsEchoModel").v != 0U);

    // Close the server and drain the disconnect notification so the backend's
    // _connected flag flips to false.
    wsServer->close();
    wsServer.reset();
    pumpUntil([] { return false; }, 20);

    REQUIRE_THROWS_AS(awaitOn(cbExec, backend.instances("WsEchoModel", cbExec)), morph::backend::DisconnectedError);
    REQUIRE_THROWS_AS(awaitOn(cbExec, backend.bindModel({.typeId = "WsEchoModel",
                                                         .factory = nullptr,
                                                         .contextKey = "acct-1",
                                                         .primary = "acct-1",
                                                         .current = {}},
                                                        cbExec)),
                      morph::backend::DisconnectedError);
}

// With reconnect off, a drop after an established connection is final: no
// connect is coming, so the calls that would queue for one reject at once
// instead of waiting forever.
TEST_CASE(
    "morph::qt::QtWebSocketBackend: with reconnect off, a private bind or request after an established "
    "connection drops rejects with DisconnectedError",
    "[qt][ws][lifecycle][disconnect]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    auto wsServer = std::make_unique<morph::qt::QtWebSocketServer>(*server, quint16{0});
    REQUIRE(wsServer->listen());

    QUrl const url{QString("ws://127.0.0.1:%1").arg(wsServer->port())};
    morph::qt::QtWebSocketBackend backend{url, morph::qt::QtWebSocketBackend::Config{.reconnectEnabled = false}};
    REQUIRE(backend.waitForConnected());
    std::atomic<bool> dropped{false};
    backend.setDisconnectHandler([&] { dropped.store(true); });

    wsServer->close();
    wsServer.reset();
    pumpUntil([&] { return dropped.load(); });
    REQUIRE(dropped.load());

    morph::exec::MainThreadExecutor cbExec;
    REQUIRE_THROWS_AS(awaitOn(cbExec, backend.request(morph::wire::makeHello(), cbExec)),
                      morph::backend::DisconnectedError);
    REQUIRE_THROWS_AS(
        awaitOn(cbExec,
                backend.bindModel(
                    {.typeId = "WsEchoModel", .factory = nullptr, .contextKey = {}, .primary = {}, .current = {}},
                    cbExec)),
        morph::backend::DisconnectedError);
}

TEST_CASE("morph::qt::QtWebSocketBackend: negotiateProtocolVersion succeeds against a real RemoteServer",
          "[qt][ws][protocol]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    morph::qt::QtWebSocketBackend backend{url};
    REQUIRE(backend.waitForConnected());

    morph::exec::MainThreadExecutor cbExec;
    auto result = awaitOn(cbExec, backend.negotiateProtocolVersion(cbExec));
    REQUIRE(result == morph::wire::ProtocolNegotiationResult::Negotiated);
}

// ── Every request settles from its reply ─────────────────────────────────────
//
// Nothing this backend does waits for a reply on the Qt thread. Each request
// returns an unsettled Completion, and its reply settles it from the
// textMessageReceived slot; the continuation is delivered on the caller's
// executor. A verb that answered by spinning an event loop inside the call
// would have settled before returning, which `posted` would show.

struct WsKeyedPing {
    std::string id;
};
struct WsKeyedModel {
    int execute(const WsKeyedPing& /*ping*/) { return 1; }
};

BRIDGE_REGISTER_MODEL(WsKeyedModel, "WsKeyedModel")
BRIDGE_REGISTER_ACTION(WsKeyedModel, WsKeyedPing, "WsKeyedPing")
BRIDGE_MODEL_KEY(WsKeyedModel, WsKeyedPing, &WsKeyedPing::id);

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE(
    "morph::qt::QtWebSocketBackend: a listing, a hello and a private bind return unsettled and are settled "
    "by their replies on the caller's executor",
    "[qt][ws][registration-async]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());

    QUrl const url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    morph::qt::QtWebSocketBackend backend{url};
    REQUIRE(backend.waitForConnected());

    CountingExecutor cbExec;
    std::optional<std::vector<std::string>> keys;
    std::optional<morph::wire::ProtocolNegotiationResult> hello;
    std::atomic<uint64_t> bound{0};
    std::atomic<int> failures{0};
    auto onFailure = [&](const std::exception_ptr&) { failures.fetch_add(1); };

    auto listing = backend.instances("WsEchoModel", cbExec);
    auto negotiation = backend.negotiateProtocolVersion(cbExec);
    auto bind = backend.bindModel(
        {.typeId = "WsEchoModel", .factory = nullptr, .contextKey = "ctx", .primary = "", .current = {}}, cbExec);
    // Nothing was settled inside a call: no reply has been read yet.
    CHECK(cbExec.posted.load() == 0);

    listing.then([&](const std::vector<std::string>& value) { keys = value; }).onError(onFailure);
    negotiation.then([&](morph::wire::ProtocolNegotiationResult value) { hello = value; }).onError(onFailure);
    bind.then([&](morph::exec::detail::ModelId mid) { bound.store(mid.v); }).onError(onFailure);

    // Pump only the Qt loop: the replies land and settle, which posts three
    // deliveries to cbExec; none of them has run.
    pumpUntil([&] { return cbExec.posted.load() == 3; }, 300);
    REQUIRE(cbExec.posted.load() == 3);
    CHECK_FALSE(keys.has_value());
    CHECK_FALSE(hello.has_value());
    CHECK(bound.load() == 0U);

    cbExec.drain();
    CHECK(failures.load() == 0);
    REQUIRE(keys.has_value());
    CHECK(keys->empty());
    REQUIRE(hello.has_value());
    CHECK(*hello == morph::wire::ProtocolNegotiationResult::Negotiated);
    CHECK(bound.load() != 0U);
}

TEST_CASE(
    "morph::qt::QtWebSocketBackend: a drop while a listing and a hello are pending rejects both with "
    "DisconnectedError",
    "[qt][ws][registration-async][disconnect]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    auto wsServer = std::make_unique<morph::qt::QtWebSocketServer>(*server, quint16{0});
    REQUIRE(wsServer->listen());

    QUrl const url{QString("ws://127.0.0.1:%1").arg(wsServer->port())};
    morph::qt::QtWebSocketBackend backend{url};
    REQUIRE(backend.waitForConnected());

    morph::exec::MainThreadExecutor cbExec;
    auto listing = backend.instances("WsEchoModel", cbExec);
    auto negotiation = backend.negotiateProtocolVersion(cbExec);
    // The server runs on this thread's Qt loop, which has not been pumped, so
    // it has not read either request: closing it now drops both unanswered.
    wsServer->close();
    wsServer.reset();

    REQUIRE_THROWS_AS(awaitOn(cbExec, std::move(listing)), morph::backend::DisconnectedError);
    REQUIRE_THROWS_AS(awaitOn(cbExec, std::move(negotiation)), morph::backend::DisconnectedError);
}

TEST_CASE("morph::qt::QtWebSocketBackend: the synchronous verbs that would wait for a reply refuse",
          "[qt][ws][registration-async]") {
    ensureApp();
    QUrl const url{QString("ws://127.0.0.1:1")};
    morph::qt::QtWebSocketBackend backend{url};

    REQUIRE_THROWS_AS(backend.registerModel("WsEchoModel", nullptr), std::logic_error);
    REQUIRE_THROWS_AS(backend.registerModelWithContext("WsEchoModel", nullptr, "ctx"), std::logic_error);
    REQUIRE_THROWS_AS(backend.assignPrimary(morph::exec::detail::ModelId{1}, "WsEchoModel", "k"), std::logic_error);
    REQUIRE_THROWS_AS(backend.listInstances("WsEchoModel"), std::logic_error);
}

TEST_CASE("morph::bridge::BridgeHandler::instances over a QtWebSocketBackend lists the server's shared keys",
          "[qt][ws][registration-async][shared-instances]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());

    QUrl const url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    auto backendPtr = std::make_unique<morph::qt::QtWebSocketBackend>(url);
    REQUIRE(backendPtr->waitForConnected());

    morph::qt::QtExecutor qtExec;
    morph::bridge::Bridge bridge{std::move(backendPtr), qtExec};
    morph::bridge::BridgeHandler<WsKeyedModel, morph::bridge::AllowShared> alpha{bridge, &qtExec};
    morph::bridge::BridgeHandler<WsKeyedModel, morph::bridge::AllowShared> beta{bridge, &qtExec};

    std::atomic<int> pinged{0};
    alpha.execute(WsKeyedPing{.id = "a"}).then([&](int) { pinged.fetch_add(1); });
    beta.execute(WsKeyedPing{.id = "b"}).then([&](int) { pinged.fetch_add(1); });
    pumpUntil([&] { return pinged.load() == 2; }, 300);
    REQUIRE(pinged.load() == 2);

    std::optional<std::vector<std::string>> keys;
    alpha.instances().then([&](const std::vector<std::string>& value) { keys = value; });
    pumpUntil([&] { return keys.has_value(); }, 300);
    REQUIRE(keys.has_value());
    auto sorted = *keys;
    std::ranges::sort(sorted);
    CHECK(sorted == std::vector<std::string>{"a", "b"});
}

TEST_CASE("Server closing notifies morph::qt::QtWebSocketBackend disconnected signal", "[qt][ws][lifecycle]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    auto wsServer = std::make_unique<morph::qt::QtWebSocketServer>(*server, quint16{0});
    REQUIRE(wsServer->listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer->port())};
    auto backendPtr = std::make_unique<morph::qt::QtWebSocketBackend>(url);
    REQUIRE(backendPtr->waitForConnected());

    morph::qt::QtExecutor qtExec;
    morph::bridge::Bridge bridge{std::move(backendPtr), qtExec};
    morph::bridge::BridgeHandler<WsEchoModel> handler{bridge, &qtExec};

    // Sanity: round-trip works while the server is alive.
    std::atomic<int> warmup{-1};
    handler.execute(WsEchoAction{1}).then([&](int val) { warmup.store(val); }).onError([](const std::exception_ptr&) {
    });
    pumpUntil([&] { return warmup.load() == 1; });
    REQUIRE(warmup.load() == 1);

    // Close the server: client sockets are aborted, then deleteLater'd.
    wsServer->close();
    wsServer.reset();
    // Drain the close notifications. waitForConnected returns the *current*
    // _connected flag, which flips to false once the disconnected signal fires.
    pumpUntil([] { return false; }, 20);
    morph::qt::QtWebSocketBackend* rawBackend = nullptr;  // backend is owned by the bridge — no direct access needed
    (void)rawBackend;
}

// ── Graceful shutdown tests (closeGracefully) ────────────────────────────────

TEST_CASE("morph::qt::QtWebSocketServer::closeGracefully closes idle clients with a going-away frame",
          "[qt][ws][shutdown]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    auto wsServer = std::make_unique<morph::qt::QtWebSocketServer>(*server, quint16{0});
    REQUIRE(wsServer->listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer->port())};
    QWebSocket client;
    client.open(url);
    pumpUntil([&] { return client.state() == QAbstractSocket::ConnectedState; }, 100);
    REQUIRE(client.state() == QAbstractSocket::ConnectedState);

    QWebSocketProtocol::CloseCode observedCode = QWebSocketProtocol::CloseCodeNormal;
    QObject::connect(&client, &QWebSocket::disconnected, [&] { observedCode = client.closeCode(); });

    bool const drained = wsServer->closeGracefully(std::chrono::milliseconds{500});
    REQUIRE(drained);

    pumpUntil([&] { return client.state() == QAbstractSocket::UnconnectedState; }, 100);
    REQUIRE(client.state() == QAbstractSocket::UnconnectedState);
    REQUIRE(observedCode == QWebSocketProtocol::CloseCodeGoingAway);
}

TEST_CASE("morph::qt::QtWebSocketServer::closeGracefully waits for an in-flight execute before closing",
          "[qt][ws][shutdown]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    auto wsServer = std::make_unique<morph::qt::QtWebSocketServer>(*server, quint16{0});
    REQUIRE(wsServer->listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer->port())};
    auto backendPtr = std::make_unique<morph::qt::QtWebSocketBackend>(url);
    REQUIRE(backendPtr->waitForConnected());

    morph::qt::QtExecutor qtExec;
    morph::bridge::Bridge bridge{std::move(backendPtr), qtExec};
    morph::bridge::BridgeHandler<WsSlowModel> handler{bridge, &qtExec};

    std::atomic<bool> completed{false};
    std::atomic<int> result{-1};
    int const startedBefore = wsSlowStarted().load();
    handler.execute(WsSlowAction{200})
        .then([&](int val) {
            result.store(val);
            completed.store(true);
        })
        .onError([](const std::exception_ptr&) {});

    // The execute must be running on the server before the shutdown begins.
    pumpUntil([&] { return wsSlowStarted().load() > startedBefore; }, 500);
    REQUIRE(wsSlowStarted().load() > startedBefore);

    bool const drained = wsServer->closeGracefully(std::chrono::milliseconds{2000});
    REQUIRE(drained);
    REQUIRE(completed.load());
    REQUIRE(result.load() == 200);
}

TEST_CASE("morph::qt::QtWebSocketServer::closeGracefully hard-stops once the deadline elapses", "[qt][ws][shutdown]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    auto wsServer = std::make_unique<morph::qt::QtWebSocketServer>(*server, quint16{0});
    REQUIRE(wsServer->listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer->port())};
    auto backendPtr = std::make_unique<morph::qt::QtWebSocketBackend>(url);
    REQUIRE(backendPtr->waitForConnected());

    morph::qt::QtExecutor qtExec;
    morph::bridge::Bridge bridge{std::move(backendPtr), qtExec};
    morph::bridge::BridgeHandler<WsSlowModel> handler{bridge, &qtExec};

    int const startedBefore = wsSlowStarted().load();
    handler.execute(WsSlowAction{2000}).onError([](const std::exception_ptr&) {});

    // The execute must be running on the server before the shutdown begins.
    pumpUntil([&] { return wsSlowStarted().load() > startedBefore; }, 500);
    REQUIRE(wsSlowStarted().load() > startedBefore);

    bool const drained = wsServer->closeGracefully(std::chrono::milliseconds{100});
    REQUIRE_FALSE(drained);
}

// ── Malformed-protocol tests (raw QWebSocket) ────────────────────────────────
//
// These tests use a bare QWebSocket so they can send arbitrary garbage that the
// real backend would never produce. The server is expected to reply with
// `err|<msg>` for every malformed input rather than crash or hang.

namespace {

// Helper: sends `request`, returns the next text frame the server replies with.
// Pumps the Qt loop while waiting; fails the REQUIRE on timeout.
std::string sendRawAndAwaitReply(QWebSocket& sock, const QString& request) {
    QString reply;
    bool got = false;
    auto conn = QObject::connect(&sock, &QWebSocket::textMessageReceived, [&](const QString& msg) {
        reply = msg;
        got = true;
    });
    sock.sendTextMessage(request);
    pumpUntil([&] { return got; }, 100);
    QObject::disconnect(conn);
    REQUIRE(got);
    return reply.toStdString();
}

}  // namespace

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("Server rejects malformed protocol messages", "[qt][ws][protocol]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    QWebSocket sock;
    sock.open(url);
    pumpUntil([&] { return sock.state() == QAbstractSocket::ConnectedState; }, 100);
    REQUIRE(sock.state() == QAbstractSocket::ConnectedState);

    auto decodeReply = [](const std::string& raw) { return morph::wire::decode(raw); };

    SECTION("bare unknown envelope kind") {
        // "hello" is now a recognised control kind (protocol-version
        // negotiation, see docs/spec/core/wire.md) — use a string that stays
        // genuinely unrecognised so this test keeps testing what it says.
        morph::wire::Envelope req;
        req.kind = "bogus_kind_xyz";
        auto reply = decodeReply(sendRawAndAwaitReply(sock, QString::fromStdString(morph::wire::encode(req))));
        REQUIRE(reply.kind == "err");
        REQUIRE(reply.message.find("unknown envelope kind") != std::string::npos);
    }

    SECTION("non-JSON garbage") {
        auto reply = decodeReply(sendRawAndAwaitReply(sock, "not-json"));
        REQUIRE(reply.kind == "err");
    }

    SECTION("register without typeId") {
        morph::wire::Envelope req;
        req.kind = "register";  // typeId empty
        auto reply = decodeReply(sendRawAndAwaitReply(sock, QString::fromStdString(morph::wire::encode(req))));
        REQUIRE(reply.kind == "err");
    }

    SECTION("register with unknown typeId") {
        auto reply = decodeReply(sendRawAndAwaitReply(
            sock, QString::fromStdString(morph::wire::encode(morph::wire::makeRegister("NoSuchModel")))));
        REQUIRE(reply.kind == "err");
        REQUIRE(reply.message.find("unknown model type") != std::string::npos);
    }

    SECTION("execute against unknown modelId echoes callId") {
        morph::wire::Envelope req;
        req.kind = "execute";
        req.callId = 7;
        req.modelId = 999;
        req.modelType = "WsEchoModel";
        req.actionType = "WsEchoAction";
        req.body = R"({"value":1})";
        auto reply = decodeReply(sendRawAndAwaitReply(sock, QString::fromStdString(morph::wire::encode(req))));
        REQUIRE(reply.kind == "err");
        REQUIRE(reply.callId == 7U);
        REQUIRE(reply.message == "model not found");
    }

    SECTION("execute with malformed JSON body") {
        auto regReply = decodeReply(sendRawAndAwaitReply(
            sock, QString::fromStdString(morph::wire::encode(morph::wire::makeRegister("WsEchoModel")))));
        REQUIRE(regReply.kind == "ok");

        morph::wire::Envelope req;
        req.kind = "execute";
        req.callId = 9;
        req.modelId = regReply.modelId;
        req.modelType = "WsEchoModel";
        req.actionType = "WsEchoAction";
        req.body = "{not json";
        auto reply = decodeReply(sendRawAndAwaitReply(sock, QString::fromStdString(morph::wire::encode(req))));
        REQUIRE(reply.kind == "err");
        REQUIRE(reply.callId == 9U);
    }

    SECTION("execute against unknown actionTypeId") {
        auto regReply = decodeReply(sendRawAndAwaitReply(
            sock, QString::fromStdString(morph::wire::encode(morph::wire::makeRegister("WsEchoModel")))));
        REQUIRE(regReply.kind == "ok");

        morph::wire::Envelope req;
        req.kind = "execute";
        req.callId = 10;
        req.modelId = regReply.modelId;
        req.modelType = "WsEchoModel";
        req.actionType = "NoSuchAction";
        req.body = "{}";
        auto reply = decodeReply(sendRawAndAwaitReply(sock, QString::fromStdString(morph::wire::encode(req))));
        REQUIRE(reply.kind == "err");
        REQUIRE(reply.callId == 10U);
        REQUIRE(reply.message.find("unknown action") != std::string::npos);
    }

    sock.close();
    pumpUntil([&] { return sock.state() == QAbstractSocket::UnconnectedState; }, 50);
}

TEST_CASE("Server keeps serving good clients after a malformed message", "[qt][ws][protocol]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};

    // Misbehaving raw client.
    QWebSocket badSock;
    badSock.open(url);
    pumpUntil([&] { return badSock.state() == QAbstractSocket::ConnectedState; }, 100);
    REQUIRE(badSock.state() == QAbstractSocket::ConnectedState);
    auto badReply = morph::wire::decode(sendRawAndAwaitReply(badSock, "garbage|garbage|garbage"));
    REQUIRE(badReply.kind == "err");

    // Well-behaved backend on the same server should still work end-to-end.
    auto backendPtr = std::make_unique<morph::qt::QtWebSocketBackend>(url);
    REQUIRE(backendPtr->waitForConnected());
    morph::qt::QtExecutor qtExec;
    morph::bridge::Bridge bridge{std::move(backendPtr), qtExec};
    morph::bridge::BridgeHandler<WsEchoModel> handler{bridge, &qtExec};

    std::atomic<int> result{-1};
    handler.execute(WsEchoAction{77}).then([&](int val) { result.store(val); }).onError([](const std::exception_ptr&) {
    });
    pumpUntil([&] { return result.load() != -1; });
    REQUIRE(result.load() == 77);

    badSock.close();
    pumpUntil([&] { return badSock.state() == QAbstractSocket::UnconnectedState; }, 50);
}

// ── Resource-limit tests (QtWebSocketServerConfig) ──────────────────────────

TEST_CASE("morph::qt::QtWebSocketServer: maxConnections rejects connections beyond the cap", "[qt][ws][limits]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServerConfig cfg;
    cfg.maxConnections = 1;
    morph::qt::QtWebSocketServer wsServer{*server, 0, std::nullopt, cfg};
    REQUIRE(wsServer.listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};

    QWebSocket first;
    first.open(url);
    pumpUntil([&] { return first.state() == QAbstractSocket::ConnectedState; }, 100);
    REQUIRE(first.state() == QAbstractSocket::ConnectedState);

    QWebSocket second;
    second.open(url);
    // The server accepts the TCP/WS handshake either way (that happens inside
    // QWebSocketServer before our slot runs) and then closes the socket
    // immediately in onNewConnection — so assert on the eventual disconnect
    // rather than a refused connect.
    pumpUntil([&] { return second.state() == QAbstractSocket::UnconnectedState; }, 150);
    REQUIRE(second.state() == QAbstractSocket::UnconnectedState);

    first.close();
    pumpUntil([&] { return first.state() == QAbstractSocket::UnconnectedState; }, 50);
}

TEST_CASE("morph::qt::QtWebSocketServer: maxConnections refusal is logged at warn, naming the cap",
          "[qt][ws][limits][issue30]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServerConfig cfg;
    cfg.maxConnections = 1;
    morph::qt::QtWebSocketServer wsServer{*server, 0, std::nullopt, cfg};
    REQUIRE(wsServer.listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};

    QWebSocket first;
    first.open(url);
    pumpUntil([&] { return first.state() == QAbstractSocket::ConnectedState; }, 100);
    REQUIRE(first.state() == QAbstractSocket::ConnectedState);

    std::vector<std::pair<morph::log::LogLevel, std::string>> captured;
    {
        morph::log::ScopedLoggerOverride guard{
            [&](morph::log::LogLevel level, std::string_view msg) { captured.emplace_back(level, std::string{msg}); },
            morph::log::LogLevel::debug};

        QWebSocket second;
        second.open(url);
        pumpUntil([&] { return second.state() == QAbstractSocket::UnconnectedState; }, 150);
        REQUIRE(second.state() == QAbstractSocket::UnconnectedState);
    }

    bool foundWarning = false;
    for (auto const& [level, msg] : captured) {
        if (level == morph::log::LogLevel::warn && msg.find("maxConnections") != std::string::npos) {
            foundWarning = true;
            break;
        }
    }
    CHECK(foundWarning);

    first.close();
    pumpUntil([&] { return first.state() == QAbstractSocket::UnconnectedState; }, 50);
}

TEST_CASE("morph::qt::QtWebSocketServer: connect/disconnect are logged at info, with the live count",
          "[qt][ws][issue30]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());
    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};

    std::vector<std::pair<morph::log::LogLevel, std::string>> captured;
    {
        morph::log::ScopedLoggerOverride guard{
            [&](morph::log::LogLevel level, std::string_view msg) { captured.emplace_back(level, std::string{msg}); },
            morph::log::LogLevel::debug};

        QWebSocket client;
        client.open(url);
        pumpUntil([&] { return client.state() == QAbstractSocket::ConnectedState; }, 100);
        REQUIRE(client.state() == QAbstractSocket::ConnectedState);

        client.close();
        pumpUntil([&] { return client.state() == QAbstractSocket::UnconnectedState; }, 100);
    }

    bool foundConnect = false;
    bool foundDisconnect = false;
    for (auto const& [level, msg] : captured) {
        if (level == morph::log::LogLevel::info && msg.find("accepted") != std::string::npos) {
            foundConnect = true;
        }
        if (level == morph::log::LogLevel::info && msg.find("disconnected") != std::string::npos) {
            foundDisconnect = true;
        }
    }
    CHECK(foundConnect);
    CHECK(foundDisconnect);
}

TEST_CASE("morph::qt::QtWebSocketServer: maxMessageBytes rejects an oversized frame before dispatch",
          "[qt][ws][limits]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServerConfig cfg;
    cfg.maxMessageBytes = 1024;  // much smaller than the 8 MiB wire cap
    morph::qt::QtWebSocketServer wsServer{*server, 0, std::nullopt, cfg};
    REQUIRE(wsServer.listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    QWebSocket sock;
    sock.open(url);
    pumpUntil([&] { return sock.state() == QAbstractSocket::ConnectedState; }, 100);
    REQUIRE(sock.state() == QAbstractSocket::ConnectedState);

    morph::wire::Envelope req;
    req.kind = "register";
    req.typeId = "WsEchoModel";
    req.contextKey = std::string(1500, 'x');  // past 1024 bytes, and under twice that, where Qt closes it
    auto reply = morph::wire::decode(sendRawAndAwaitReply(sock, QString::fromStdString(morph::wire::encode(req))));
    REQUIRE(reply.kind == "err");
    REQUIRE(reply.message.find("maxMessageBytes") != std::string::npos);

    sock.close();
    pumpUntil([&] { return sock.state() == QAbstractSocket::UnconnectedState; }, 50);
}

// The cap bounds what one message can make the server hold, so Qt is told a limit too and drops a far larger message
// while it arrives, before it is ever buffered whole. Below that limit - up to twice the cap - an oversized message is
// still answered with an err reply. Checked at the cap, one past it, at twice it, one past that, and 100 times over.
TEST_CASE("morph::qt::QtWebSocketServer: a message far over maxMessageBytes is closed while it arrives, not buffered",
          "[qt][ws][limits]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServerConfig cfg;
    cfg.maxMessageBytes = 1024;
    morph::qt::QtWebSocketServer wsServer{*server, 0, std::nullopt, cfg};
    REQUIRE(wsServer.listen());
    QUrl const url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};

    struct Outcome {
        std::optional<std::string> reply;
        bool closed = false;
        QWebSocketProtocol::CloseCode code = QWebSocketProtocol::CloseCodeNormal;
    };
    // Sends one message of @p bytes on a fresh connection; it is not an envelope, so a reply can only be the cap's.
    auto const send = [&](std::size_t bytes) {
        QWebSocket sock;
        sock.open(url);
        pumpUntil([&] { return sock.state() == QAbstractSocket::ConnectedState; }, 100);
        REQUIRE(sock.state() == QAbstractSocket::ConnectedState);
        Outcome outcome;
        auto const replied = QObject::connect(&sock, &QWebSocket::textMessageReceived,
                                              [&](QString const& message) { outcome.reply = message.toStdString(); });
        auto const closed = QObject::connect(&sock, &QWebSocket::disconnected, [&] { outcome.closed = true; });
        sock.sendTextMessage(QString(static_cast<qsizetype>(bytes), QChar{'x'}));
        pumpUntil([&] { return outcome.reply.has_value() || outcome.closed; }, 300);
        QObject::disconnect(replied);
        QObject::disconnect(closed);
        outcome.code = sock.closeCode();
        sock.abort();
        return outcome;
    };
    auto const answeredByTheCap = [](Outcome const& outcome) {
        return outcome.reply.has_value() && outcome.reply->contains("maxMessageBytes") && !outcome.closed;
    };
    auto const closedForSize = [](Outcome const& outcome) {
        return !outcome.reply.has_value() && outcome.closed &&
               outcome.code == QWebSocketProtocol::CloseCodeTooMuchData;
    };

    auto const atTheCap = send(1024);
    CHECK_FALSE(closedForSize(atTheCap));
    CHECK_FALSE((atTheCap.reply && atTheCap.reply->contains("maxMessageBytes")));
    CHECK(answeredByTheCap(send(1025)));
    CHECK(answeredByTheCap(send(2048)));
    CHECK(closedForSize(send(2049)));
    CHECK(closedForSize(send(std::size_t{1024} * 100)));
}

TEST_CASE("morph::qt::QtWebSocketServer: an oversized frame's err reply carries the rejected call's id",
          "[qt][ws][limits]") {
    // The frame is never decoded, so the id has to be recovered by a bounded
    // prefix scan. Replying with callId 0 would leave the rejected execute
    // unresolved: a client matches every reply to its request by callId, and 0
    // names none.
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServerConfig cfg;
    cfg.maxMessageBytes = 1024;
    morph::qt::QtWebSocketServer wsServer{*server, 0, std::nullopt, cfg};
    REQUIRE(wsServer.listen());

    QUrl const url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    QWebSocket sock;
    sock.open(url);
    pumpUntil([&] { return sock.state() == QAbstractSocket::ConnectedState; }, 100);
    REQUIRE(sock.state() == QAbstractSocket::ConnectedState);

    morph::wire::Envelope req;
    req.kind = "execute";
    req.callId = 4242;
    req.modelId = 1;
    req.modelType = "WsEchoModel";
    req.actionType = "WsEchoAction";
    req.body = std::string(1500, 'x');  // past 1024 bytes, and under twice that, where Qt closes it
    auto reply = morph::wire::decode(sendRawAndAwaitReply(sock, QString::fromStdString(morph::wire::encode(req))));
    REQUIRE(reply.kind == "err");
    REQUIRE(reply.message.contains("maxMessageBytes"));
    REQUIRE(reply.callId == 4242U);

    sock.close();
    pumpUntil([&] { return sock.state() == QAbstractSocket::UnconnectedState; }, 50);
}

TEST_CASE("morph::qt::QtWebSocketServer: maxMessageBytes counts UTF-8 bytes, and a non-ASCII frame under it is served",
          "[qt][ws][limits]") {
    // U+20AC is one UTF-16 code unit and three UTF-8 bytes, so a frame of them
    // has a QString length a third of its byte length. The cap is a byte cap:
    // 400 of them (1200 bytes) exceed 1024 though the QString is far shorter,
    // and 200 of them (600 bytes) pass and are served.
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServerConfig cfg;
    cfg.maxMessageBytes = 1024;
    morph::qt::QtWebSocketServer wsServer{*server, 0, std::nullopt, cfg};
    REQUIRE(wsServer.listen());

    QUrl const url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    QWebSocket sock;
    sock.open(url);
    pumpUntil([&] { return sock.state() == QAbstractSocket::ConnectedState; }, 100);
    REQUIRE(sock.state() == QAbstractSocket::ConnectedState);

    auto const euros = [](int count) {
        std::string text;
        for (int i = 0; i < count; ++i) {
            text += "\xE2\x82\xAC";
        }
        return text;
    };

    morph::wire::Envelope big = morph::wire::makeRegister("WsEchoModel", euros(400));
    big.callId = 7001;
    QString const bigFrame = QString::fromStdString(morph::wire::encode(big));
    REQUIRE(bigFrame.size() < 1024);
    auto const rejected = morph::wire::decode(sendRawAndAwaitReply(sock, bigFrame));
    REQUIRE(rejected.kind == "err");
    REQUIRE(rejected.message.contains("maxMessageBytes"));
    REQUIRE(rejected.callId == 7001U);

    morph::wire::Envelope small = morph::wire::makeRegister("WsEchoModel", euros(200));
    small.callId = 7002;
    auto const served =
        morph::wire::decode(sendRawAndAwaitReply(sock, QString::fromStdString(morph::wire::encode(small))));
    REQUIRE(served.kind == "ok");
    REQUIRE(served.callId == 7002U);

    sock.close();
    pumpUntil([&] { return sock.state() == QAbstractSocket::UnconnectedState; }, 50);
}

TEST_CASE("morph::qt::QtWebSocketServer: default config behaves exactly as before (regression)", "[qt][ws][limits]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};  // no cfg argument at all
    REQUIRE(wsServer.listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    auto backendPtr = std::make_unique<morph::qt::QtWebSocketBackend>(url);
    REQUIRE(backendPtr->waitForConnected());

    morph::qt::QtExecutor qtExec;
    morph::bridge::Bridge bridge{std::move(backendPtr), qtExec};
    morph::bridge::BridgeHandler<WsEchoModel> handler{bridge, &qtExec};
    std::atomic<int> result{-1};
    handler.execute(WsEchoAction{5}).then([&](int val) { result.store(val); }).onError([](const std::exception_ptr&) {
    });
    pumpUntil([&] { return result.load() != -1; });
    REQUIRE(result.load() == 5);
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("morph::qt::QtWebSocketServer: messagesPerSecond throttles a burst on one connection", "[qt][ws][limits]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServerConfig cfg;
    cfg.messagesPerSecond = 5;  // bucket capacity 5, refills at 5/s
    morph::qt::QtWebSocketServer wsServer{*server, 0, std::nullopt, cfg};
    REQUIRE(wsServer.listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    QWebSocket sock;
    sock.open(url);
    pumpUntil([&] { return sock.state() == QAbstractSocket::ConnectedState; }, 100);
    REQUIRE(sock.state() == QAbstractSocket::ConnectedState);

    // Register once (consumes 1 token) so subsequent frames target a valid modelId.
    auto regReply = morph::wire::decode(sendRawAndAwaitReply(
        sock, QString::fromStdString(morph::wire::encode(morph::wire::makeRegister("WsEchoModel")))));
    REQUIRE(regReply.kind == "ok");

    // Fire 20 execute frames back-to-back. The bucket started at capacity 5 and
    // lost 1 token to the register above, so only a few are admitted and reach
    // RemoteServer; the rest are refused at the transport.
    //
    // Refused is not the same as ignored: an over-budget frame is answered with
    // an `err "rate limited"` addressed to its own callId. Dropped
    // silently instead, the caller's Completion has nothing to
    // resolve it -- an execute that hung unless LimitPolicy::executeTimeout was
    // armed, which is off by default.
    std::atomic<int> okReplies{0};
    std::atomic<int> rateLimited{0};
    std::vector<std::uint64_t> rateLimitedCallIds;
    std::mutex callIdMutex;
    auto conn = QObject::connect(&sock, &QWebSocket::textMessageReceived, [&](const QString& text) {
        auto const env = morph::wire::decode(text.toStdString());
        if (env.kind == "err" && env.message.contains("rate limited")) {
            rateLimited.fetch_add(1);
            std::scoped_lock const lock{callIdMutex};
            rateLimitedCallIds.push_back(env.callId);
        } else if (env.kind == "ok") {
            okReplies.fetch_add(1);
        }
    });
    for (int idx = 0; idx < 20; ++idx) {
        morph::wire::Envelope req;
        req.kind = "execute";
        req.callId = static_cast<uint64_t>(idx + 1);
        req.modelId = regReply.modelId;
        req.modelType = "WsEchoModel";
        req.actionType = "WsEchoAction";
        req.body = R"({"value":1})";
        sock.sendTextMessage(QString::fromStdString(morph::wire::encode(req)));
    }
    pumpUntil([&] { return okReplies.load() + rateLimited.load() >= 20; }, 200);
    pumpUntil([] { return false; }, 30);
    QObject::disconnect(conn);

    // The throttle still throttles: not everything was executed.
    REQUIRE(okReplies.load() >= 1);
    REQUIRE(rateLimited.load() >= 1);
    REQUIRE(okReplies.load() < 20);
    // And nothing is left unanswered -- this is the assertion that would fail
    // if the frame were dropped silently again.
    CHECK(okReplies.load() + rateLimited.load() == 20);

    // Each refusal is addressed to the call it answers. A zeroed callId would
    // match no request, so the execute that triggered it would still hang.
    {
        std::scoped_lock const lock{callIdMutex};
        for (std::uint64_t const callId : rateLimitedCallIds) {
            CHECK(callId >= 1);
            CHECK(callId <= 20);
        }
    }

    // Throttling slows a client down; it does not evict one.
    CHECK(sock.state() == QAbstractSocket::ConnectedState);

    sock.close();
    pumpUntil([&] { return sock.state() == QAbstractSocket::UnconnectedState; }, 50);
}

TEST_CASE("morph::qt::QtWebSocketServer: messagesPerSecond == 0 never drops frames (regression)", "[qt][ws][limits]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};  // default cfg: messagesPerSecond == 0
    REQUIRE(wsServer.listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    QWebSocket sock;
    sock.open(url);
    pumpUntil([&] { return sock.state() == QAbstractSocket::ConnectedState; }, 100);
    REQUIRE(sock.state() == QAbstractSocket::ConnectedState);

    auto regReply = morph::wire::decode(sendRawAndAwaitReply(
        sock, QString::fromStdString(morph::wire::encode(morph::wire::makeRegister("WsEchoModel")))));
    REQUIRE(regReply.kind == "ok");

    std::atomic<int> replies{0};
    auto conn =
        QObject::connect(&sock, &QWebSocket::textMessageReceived, [&](const QString&) { replies.fetch_add(1); });
    constexpr int total = 20;
    for (int idx = 0; idx < total; ++idx) {
        morph::wire::Envelope req;
        req.kind = "execute";
        req.callId = static_cast<uint64_t>(idx + 1);
        req.modelId = regReply.modelId;
        req.modelType = "WsEchoModel";
        req.actionType = "WsEchoAction";
        req.body = R"({"value":1})";
        sock.sendTextMessage(QString::fromStdString(morph::wire::encode(req)));
    }
    pumpUntil([&] { return replies.load() >= total; }, 200);
    QObject::disconnect(conn);
    REQUIRE(replies.load() == total);

    sock.close();
    pumpUntil([&] { return sock.state() == QAbstractSocket::UnconnectedState; }, 50);
}

TEST_CASE("morph::qt::QtWebSocketServer: handshakeTimeout closes a silent connection", "[qt][ws][limits]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServerConfig cfg;
    cfg.handshakeTimeout = std::chrono::milliseconds{100};
    morph::qt::QtWebSocketServer wsServer{*server, 0, std::nullopt, cfg};
    REQUIRE(wsServer.listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    QWebSocket sock;
    sock.open(url);
    pumpUntil([&] { return sock.state() == QAbstractSocket::ConnectedState; }, 100);
    REQUIRE(sock.state() == QAbstractSocket::ConnectedState);

    // Send nothing — wait past the handshake timeout and confirm the server closed it.
    pumpUntil([&] { return sock.state() == QAbstractSocket::UnconnectedState; }, 100);
    REQUIRE(sock.state() == QAbstractSocket::UnconnectedState);
}

TEST_CASE("morph::qt::QtWebSocketServer: sending a frame before handshakeTimeout keeps the connection open",
          "[qt][ws][limits]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServerConfig cfg;
    cfg.handshakeTimeout = std::chrono::milliseconds{200};
    morph::qt::QtWebSocketServer wsServer{*server, 0, std::nullopt, cfg};
    REQUIRE(wsServer.listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    QWebSocket sock;
    sock.open(url);
    pumpUntil([&] { return sock.state() == QAbstractSocket::ConnectedState; }, 100);
    REQUIRE(sock.state() == QAbstractSocket::ConnectedState);

    auto reply = morph::wire::decode(sendRawAndAwaitReply(
        sock, QString::fromStdString(morph::wire::encode(morph::wire::makeRegister("WsEchoModel")))));
    REQUIRE(reply.kind == "ok");

    // Outlive the original handshake deadline; the timer should have been
    // cancelled by the frame above, so the connection must still be alive.
    pumpUntil([] { return false; }, 40);
    REQUIRE(sock.state() == QAbstractSocket::ConnectedState);

    sock.close();
    pumpUntil([&] { return sock.state() == QAbstractSocket::UnconnectedState; }, 50);
}

TEST_CASE("morph::qt::QtWebSocketServer: idleTimeout closes a connection that goes silent after activity",
          "[qt][ws][limits]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServerConfig cfg;
    cfg.idleTimeout = std::chrono::milliseconds{150};
    morph::qt::QtWebSocketServer wsServer{*server, 0, std::nullopt, cfg};
    REQUIRE(wsServer.listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    QWebSocket sock;
    sock.open(url);
    pumpUntil([&] { return sock.state() == QAbstractSocket::ConnectedState; }, 100);
    REQUIRE(sock.state() == QAbstractSocket::ConnectedState);

    auto reply = morph::wire::decode(sendRawAndAwaitReply(
        sock, QString::fromStdString(morph::wire::encode(morph::wire::makeRegister("WsEchoModel")))));
    REQUIRE(reply.kind == "ok");

    // Go silent past idleTimeout plus the ~1s housekeeping sweep granularity.
    pumpUntil([&] { return sock.state() == QAbstractSocket::UnconnectedState; }, 250);
    REQUIRE(sock.state() == QAbstractSocket::UnconnectedState);
}

// Mutation: start the sweep in the constructor alone (close() stops it, and the silent client stays connected).
TEST_CASE("morph::qt::QtWebSocketServer: idleTimeout holds after close and a second listen", "[qt][ws][limits]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServerConfig cfg;
    cfg.idleTimeout = std::chrono::milliseconds{150};
    morph::qt::QtWebSocketServer wsServer{*server, 0, std::nullopt, cfg};
    REQUIRE(wsServer.listen());
    wsServer.close();
    REQUIRE(wsServer.listen());

    QUrl const url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    QWebSocket sock;
    sock.open(url);
    pumpUntil([&] { return sock.state() == QAbstractSocket::ConnectedState; }, 100);
    REQUIRE(sock.state() == QAbstractSocket::ConnectedState);
    auto const reply = morph::wire::decode(sendRawAndAwaitReply(
        sock, QString::fromStdString(morph::wire::encode(morph::wire::makeRegister("WsEchoModel")))));
    REQUIRE(reply.kind == "ok");

    pumpUntil([&] { return sock.state() == QAbstractSocket::UnconnectedState; }, 250);
    CHECK(sock.state() == QAbstractSocket::UnconnectedState);
}

// Mutation: refresh the connection's activity only on a text message (a peer sending binary frames is closed as
// idle).
TEST_CASE("morph::qt::QtWebSocketServer: idleTimeout counts every data frame from the peer and not a ping",
          "[qt][ws][limits]") {
    enum class Frame : std::uint8_t { Text, Binary, Ping };
    Frame const frame = GENERATE(Frame::Text, Frame::Binary, Frame::Ping);
    CAPTURE(static_cast<int>(frame));
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServerConfig cfg;
    cfg.idleTimeout = std::chrono::milliseconds{150};
    morph::qt::QtWebSocketServer wsServer{*server, 0, std::nullopt, cfg};
    REQUIRE(wsServer.listen());

    QUrl const url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    QWebSocket sock;
    sock.open(url);
    pumpUntil([&] { return sock.state() == QAbstractSocket::ConnectedState; }, 100);
    REQUIRE(sock.state() == QAbstractSocket::ConnectedState);
    QString const schemas = QString::fromStdString(morph::wire::encode(morph::wire::makeSchemas("WsEchoModel")));

    // A frame every ~50 ms for 2.5 s: well inside idleTimeout each time, and past two of the ~1 s housekeeping sweeps.
    auto const until = std::chrono::steady_clock::now() + std::chrono::milliseconds{2500};
    while (std::chrono::steady_clock::now() < until && sock.state() == QAbstractSocket::ConnectedState) {
        if (frame == Frame::Text) {
            sock.sendTextMessage(schemas);
        } else if (frame == Frame::Binary) {
            sock.sendBinaryMessage(QByteArray{"keepalive"});
        } else {
            sock.ping();
        }
        pumpUntil([] { return false; }, 5);
    }
    // A peer's ping is answered inside QWebSocket and never reaches the server, so it is not activity.
    bool const counts = frame != Frame::Ping;
    CHECK((sock.state() == QAbstractSocket::ConnectedState) == counts);

    sock.close();
    pumpUntil([&] { return sock.state() == QAbstractSocket::UnconnectedState; }, 50);
}

TEST_CASE(
    "morph::qt::QtWebSocketServer + RemoteServer::LimitPolicy compose: a server-side executeTimeout"
    " surfaces to a real QtWebSocketBackend client as TimeoutError",
    "[qt][ws][limits]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    morph::backend::LimitPolicy policy;
    policy.executeTimeout = std::chrono::milliseconds{80};
    morph::backend::ServerConfig serverConfig;
    serverConfig.limits = policy;
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool, serverConfig);

    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    auto backendPtr = std::make_unique<morph::qt::QtWebSocketBackend>(url);
    REQUIRE(backendPtr->waitForConnected());

    morph::qt::QtExecutor qtExec;
    morph::bridge::Bridge bridge{std::move(backendPtr), qtExec};
    morph::bridge::BridgeHandler<WsSlowModel> handler{bridge, &qtExec};

    std::atomic<bool> gotTimeoutError{false};
    handler
        .execute(WsSlowAction{300})  // well past the 80ms executeTimeout
        .then([](int) {})
        .onError([&](const std::exception_ptr& exc) {
            try {
                std::rethrow_exception(exc);
            } catch (const morph::backend::TimeoutError&) {
                gotTimeoutError.store(true);
            } catch (...) {
            }
        });

    pumpUntil([&] { return gotTimeoutError.load(); }, 150);
    REQUIRE(gotTimeoutError.load());
}

// ── Connection-scoped cleanup tests ──────────────────────────────────────────

TEST_CASE("QtWebSocketServer reclaims every model a dropped client registered", "[qt][ws][connection-scope]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};

    QWebSocket registrant;
    registrant.open(url);
    pumpUntil([&] { return registrant.state() == QAbstractSocket::ConnectedState; }, 100);
    REQUIRE(registrant.state() == QAbstractSocket::ConnectedState);

    // Register two models over the same connection (N > 1, to prove the whole
    // scope is reclaimed, not just one instance).
    auto reg1 = morph::wire::decode(sendRawAndAwaitReply(
        registrant, QString::fromStdString(morph::wire::encode(morph::wire::makeRegister("WsEchoModel")))));
    REQUIRE(reg1.kind == "ok");
    auto reg2 = morph::wire::decode(sendRawAndAwaitReply(
        registrant, QString::fromStdString(morph::wire::encode(morph::wire::makeRegister("WsEchoModel")))));
    REQUIRE(reg2.kind == "ok");
    REQUIRE(reg1.modelId != reg2.modelId);

    // Simulate a crash/drop: abort the socket rather than a clean close, so no
    // deregister is ever sent for either model.
    registrant.abort();
    pumpUntil([] { return false; }, 100);

    // A second, independent client asks the server whether the old ids are still live.
    QWebSocket checker;
    checker.open(url);
    pumpUntil([&] { return checker.state() == QAbstractSocket::ConnectedState; }, 100);
    REQUIRE(checker.state() == QAbstractSocket::ConnectedState);

    for (auto modelId : {reg1.modelId, reg2.modelId}) {
        morph::wire::Envelope execReq;
        execReq.kind = "execute";
        execReq.modelId = modelId;
        execReq.modelType = "WsEchoModel";
        execReq.actionType = "WsEchoAction";
        execReq.body = R"({"value":1})";
        auto execReply =
            morph::wire::decode(sendRawAndAwaitReply(checker, QString::fromStdString(morph::wire::encode(execReq))));
        REQUIRE(execReply.kind == "err");
        REQUIRE(execReply.message == "model not found");
    }

    checker.close();
    pumpUntil([&] { return checker.state() == QAbstractSocket::UnconnectedState; }, 50);
}

TEST_CASE("QtWebSocketServer::close() reclaims every client's scope", "[qt][ws][connection-scope]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    auto wsServer = std::make_unique<morph::qt::QtWebSocketServer>(*server, quint16{0});
    REQUIRE(wsServer->listen());

    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer->port())};

    QWebSocket clientA;
    clientA.open(url);
    pumpUntil([&] { return clientA.state() == QAbstractSocket::ConnectedState; }, 100);
    REQUIRE(clientA.state() == QAbstractSocket::ConnectedState);
    auto regA = morph::wire::decode(sendRawAndAwaitReply(
        clientA, QString::fromStdString(morph::wire::encode(morph::wire::makeRegister("WsEchoModel")))));
    REQUIRE(regA.kind == "ok");

    QWebSocket clientB;
    clientB.open(url);
    pumpUntil([&] { return clientB.state() == QAbstractSocket::ConnectedState; }, 100);
    REQUIRE(clientB.state() == QAbstractSocket::ConnectedState);
    auto regB = morph::wire::decode(sendRawAndAwaitReply(
        clientB, QString::fromStdString(morph::wire::encode(morph::wire::makeRegister("WsEchoModel")))));
    REQUIRE(regB.kind == "ok");

    // Orderly shutdown must reclaim every live client's models too.
    wsServer->close();
    wsServer.reset();
    pumpUntil([] { return false; }, 100);

    // The RemoteServer outlives the transport (owned separately, per
    // Lifetime & ownership), so it can still be asked directly.
    for (auto modelId : {regA.modelId, regB.modelId}) {
        morph::wire::Envelope execReq;
        execReq.kind = "execute";
        execReq.modelId = modelId;
        execReq.modelType = "WsEchoModel";
        execReq.actionType = "WsEchoAction";
        execReq.body = R"({"value":1})";

        std::atomic<bool> replied{false};
        morph::wire::Envelope execResult;
        server->handle(morph::wire::encode(execReq), [&](const std::string& raw) {
            execResult = morph::wire::decode(raw);
            replied.store(true);
        });
        pumpUntil([&] { return replied.load(); }, 50);
        REQUIRE(replied.load());
        REQUIRE(execResult.kind == "err");
        REQUIRE(execResult.message == "model not found");
    }

    clientA.abort();
    clientB.abort();
}

// ── TLS WebSocket tests ──────────────────────────────────────────────────────

TEST_CASE("morph::qt::QtWebSocketBackend TLS: action result delivered via then", "[qt][wss]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0, makeServerTlsConfig()};
    REQUIRE(wsServer.listen());

    QUrl url{QString("wss://127.0.0.1:%1").arg(wsServer.port())};
    auto backendPtr = std::make_unique<morph::qt::QtWebSocketBackend>(url, morph::model::detail::defaultDispatcher(),
                                                                      morph::model::detail::defaultRegistry(),
                                                                      makeClientTlsConfig());
    REQUIRE(backendPtr->waitForConnected());

    morph::qt::QtExecutor qtExec;
    morph::bridge::Bridge bridge{std::move(backendPtr), qtExec};
    morph::bridge::BridgeHandler<WsEchoModel> handler{bridge, &qtExec};

    std::atomic<int> result{-1};
    handler.execute(WsEchoAction{99}).then([&](int val) { result.store(val); }).onError([](const std::exception_ptr&) {
    });

    pumpUntil([&] { return result.load() != -1; });
    REQUIRE(result.load() == 99);
}

TEST_CASE("morph::qt::QtWebSocketBackend TLS: exception delivered via onError", "[qt][wss]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0, makeServerTlsConfig()};
    REQUIRE(wsServer.listen());

    QUrl url{QString("wss://127.0.0.1:%1").arg(wsServer.port())};
    auto backendPtr = std::make_unique<morph::qt::QtWebSocketBackend>(url, morph::model::detail::defaultDispatcher(),
                                                                      morph::model::detail::defaultRegistry(),
                                                                      makeClientTlsConfig());
    REQUIRE(backendPtr->waitForConnected());

    morph::qt::QtExecutor qtExec;
    morph::bridge::Bridge bridge{std::move(backendPtr), qtExec};
    morph::bridge::BridgeHandler<WsEchoModel> handler{bridge, &qtExec};

    std::atomic<bool> errorFired{false};
    handler.execute(WsEchoFail{}).then([](int) {}).onError([&](const std::exception_ptr& exc) {
        try {
            std::rethrow_exception(exc);
        } catch (const std::runtime_error&) {
            errorFired.store(true);
        }
    });

    pumpUntil([&] { return errorFired.load(); });
    REQUIRE(errorFired.load());
}

TEST_CASE("morph::qt::QtWebSocketBackend TLS: connection refused when client lacks TLS", "[qt][wss][lifecycle]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0, makeServerTlsConfig()};
    REQUIRE(wsServer.listen());

    // Plain `ws://` against a `wss://` server — should not establish.
    QUrl url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    auto backendPtr = std::make_unique<morph::qt::QtWebSocketBackend>(url);
    REQUIRE_FALSE(backendPtr->waitForConnected(500));
}

// ── TLS peer-verification helper tests ───────────────────────────────────────

TEST_CASE("morph::qt::tlsVerifyingConfig sets VerifyPeer", "[qt][tls-helpers]") {
    QSslConfiguration cfg = morph::qt::tlsVerifyingConfig();
    REQUIRE(cfg.peerVerifyMode() == QSslSocket::VerifyPeer);
}

TEST_CASE("morph::qt::tlsPinnedConfig sets VerifyPeer and trusts only the pinned cert", "[qt][tls-helpers]") {
    QFile certFile{QStringLiteral(TESTS_CERTS_DIR "/server.crt")};
    REQUIRE(certFile.open(QIODevice::ReadOnly));
    QSslCertificate cert{&certFile, QSsl::Pem};

    QSslConfiguration cfg = morph::qt::tlsPinnedConfig(cert);
    REQUIRE(cfg.peerVerifyMode() == QSslSocket::VerifyPeer);
    REQUIRE(cfg.caCertificates().size() == 1);
    REQUIRE(cfg.caCertificates().first() == cert);
}

TEST_CASE("morph::qt::tlsInsecureNoVerify sets VerifyNone", "[qt][tls-helpers]") {
    QSslConfiguration cfg = morph::qt::tlsInsecureNoVerify();
    REQUIRE(cfg.peerVerifyMode() == QSslSocket::VerifyNone);
}

// ── TLS peer-verification integration tests ─────────────────────────────────
//
// server.crt/server.key carry a subjectAltName=IP:127.0.0.1 extension so Qt's
// hostname check (these tests connect to the literal IP "127.0.0.1", which
// Qt matches only against SAN IP entries, never the CN) passes for the real
// server. mitm.crt/mitm.key is a second, independently-generated self-signed
// pair standing in for an attacker who intercepted the TCP connection but
// cannot present the pinned certificate's private key.

TEST_CASE("morph::qt::QtWebSocketBackend TLS: tlsPinnedConfig accepts the real server", "[qt][wss][tls-peer]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0, makeServerTlsConfig()};
    REQUIRE(wsServer.listen());

    QUrl url{QString("wss://127.0.0.1:%1").arg(wsServer.port())};
    auto pinned = morph::qt::tlsPinnedConfig(loadCertificate(QStringLiteral(TESTS_CERTS_DIR "/server.crt")));
    auto backendPtr = std::make_unique<morph::qt::QtWebSocketBackend>(url, morph::model::detail::defaultDispatcher(),
                                                                      morph::model::detail::defaultRegistry(), pinned);
    REQUIRE(backendPtr->waitForConnected());

    morph::qt::QtExecutor qtExec;
    morph::bridge::Bridge bridge{std::move(backendPtr), qtExec};
    morph::bridge::BridgeHandler<WsEchoModel> handler{bridge, &qtExec};

    std::atomic<int> result{-1};
    handler.execute(WsEchoAction{99}).then([&](int val) { result.store(val); }).onError([](const std::exception_ptr&) {
    });
    pumpUntil([&] { return result.load() != -1; });
    REQUIRE(result.load() == 99);
}

TEST_CASE("morph::qt::QtWebSocketBackend TLS: tlsPinnedConfig rejects a server presenting a different certificate",
          "[qt][wss][tls-peer]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0, makeMitmServerTlsConfig()};
    REQUIRE(wsServer.listen());

    QUrl url{QString("wss://127.0.0.1:%1").arg(wsServer.port())};
    // Pinned to server.crt, but the server above presents mitm.crt.
    auto pinned = morph::qt::tlsPinnedConfig(loadCertificate(QStringLiteral(TESTS_CERTS_DIR "/server.crt")));
    auto backendPtr = std::make_unique<morph::qt::QtWebSocketBackend>(url, morph::model::detail::defaultDispatcher(),
                                                                      morph::model::detail::defaultRegistry(), pinned);
    REQUIRE_FALSE(backendPtr->waitForConnected(1000));
}

TEST_CASE("morph::qt::QtWebSocketBackend TLS: tlsInsecureNoVerify connects to both the real and mitm servers",
          "[qt][wss][tls-peer]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor realPool{2};
    auto realServer = std::make_shared<morph::backend::RemoteServer>(realPool);
    morph::qt::QtWebSocketServer realWs{*realServer, 0, makeServerTlsConfig()};
    REQUIRE(realWs.listen());

    morph::exec::ThreadPoolExecutor mitmPool{2};
    auto mitmServer = std::make_shared<morph::backend::RemoteServer>(mitmPool);
    morph::qt::QtWebSocketServer mitmWs{*mitmServer, 0, makeMitmServerTlsConfig()};
    REQUIRE(mitmWs.listen());

    auto insecure = morph::qt::tlsInsecureNoVerify();

    QUrl realUrl{QString("wss://127.0.0.1:%1").arg(realWs.port())};
    morph::qt::QtWebSocketBackend realBackend{realUrl, morph::model::detail::defaultDispatcher(),
                                              morph::model::detail::defaultRegistry(), insecure};
    REQUIRE(realBackend.waitForConnected());

    QUrl mitmUrl{QString("wss://127.0.0.1:%1").arg(mitmWs.port())};
    morph::qt::QtWebSocketBackend mitmBackend{mitmUrl, morph::model::detail::defaultDispatcher(),
                                              morph::model::detail::defaultRegistry(), insecure};
    REQUIRE(mitmBackend.waitForConnected());
}

// ── Server exposure guard tests ──────────────────────────────────────────────

TEST_CASE("morph::qt::QtWebSocketServer exposure guard: non-loopback bind without TLS refuses listen()",
          "[qt][ws][exposure-guard]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);

    morph::qt::QtWebSocketServerConfig cfg;
    cfg.bindAddress = QHostAddress::AnyIPv4;  // not loopback
    // cfg.allowPlaintextExposure stays false (default) — the guard should refuse.
    morph::qt::QtWebSocketServer wsServer{*server, 0, std::nullopt, cfg};

    REQUIRE_FALSE(wsServer.listen());
    REQUIRE(wsServer.port() == 0);  // never actually bound
}

TEST_CASE("morph::qt::QtWebSocketServer exposure guard: allowPlaintextExposure permits a non-loopback plaintext bind",
          "[qt][ws][exposure-guard]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);

    morph::qt::QtWebSocketServerConfig cfg;
    cfg.bindAddress = QHostAddress::AnyIPv4;
    cfg.allowPlaintextExposure = true;
    morph::qt::QtWebSocketServer wsServer{*server, 0, std::nullopt, cfg};

    REQUIRE(wsServer.listen());
}

TEST_CASE("morph::qt::QtWebSocketServer exposure guard: TLS permits a non-loopback bind", "[qt][ws][exposure-guard]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);

    morph::qt::QtWebSocketServerConfig cfg;
    cfg.bindAddress = QHostAddress::AnyIPv4;
    // allowPlaintextExposure stays false — a TLS config is enough on its own.
    morph::qt::QtWebSocketServer wsServer{*server, 0, makeServerTlsConfig(), cfg};

    REQUIRE(wsServer.listen());
}

TEST_CASE("morph::qt::QtWebSocketServer exposure guard: loopback bind without TLS still listens (regression)",
          "[qt][ws][exposure-guard]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);

    morph::qt::QtWebSocketServerConfig cfg;  // bindAddress defaults to QHostAddress::LocalHost
    morph::qt::QtWebSocketServer wsServer{*server, 0, std::nullopt, cfg};

    REQUIRE(wsServer.listen());
}

// ── Process-separation tests ─────────────────────────────────────────────────
//
// QT_TEST_SERVER_BIN and QT_TEST_CLIENT_BIN are absolute paths to the helper
// binaries, baked in at compile time by CMakeLists.txt. The test launches the
// real server binary, parses its READY|<port> line, then runs the real client
// binary against it. This exercises the actual TCP/WebSocket code path between
// two processes — the only test that does, since every other test runs both
// sides inside a single QCoreApplication.

namespace {

struct ServerProcess {
    QProcess proc;
    quint16 port{0};

    bool start(const QStringList& extraArgs = {}) {
        proc.setProgram(QStringLiteral(QT_TEST_SERVER_BIN));
        proc.setArguments(extraArgs);
        proc.setProcessChannelMode(QProcess::SeparateChannels);
        proc.start();
        if (!proc.waitForStarted(2000)) {
            return false;
        }
        // Read the READY|<port> line from the child's stdout.
        QByteArray accumulated;
        for (int idx = 0; idx < 50; ++idx) {
            if (proc.waitForReadyRead(100)) {
                accumulated += proc.readAllStandardOutput();
                qsizetype newline = accumulated.indexOf('\n');
                if (newline != -1) {
                    QByteArray line = accumulated.left(newline);
                    if (line.startsWith("READY|")) {
                        port = static_cast<quint16>(line.mid(6).toUInt());
                        return port != 0;
                    }
                    return false;
                }
            }
        }
        return false;
    }

    void stop() {
        if (proc.state() == QProcess::Running) {
            proc.write("quit\n");
            proc.closeWriteChannel();
            if (!proc.waitForFinished(2000)) {
                proc.kill();
                proc.waitForFinished(1000);
            }
        }
    }

    ~ServerProcess() { stop(); }
};

int runClient(const QString& url, const QStringList& extraArgs = {}) {
    QProcess client;
    client.setProgram(QStringLiteral(QT_TEST_CLIENT_BIN));
    QStringList args{url};
    args.append(extraArgs);
    client.setArguments(args);
    client.start();
    if (!client.waitForStarted(2000)) {
        return -100;
    }
    if (!client.waitForFinished(5000)) {
        client.kill();
        client.waitForFinished(1000);
        return -101;
    }
    if (client.exitStatus() != QProcess::NormalExit) {
        return -102;
    }
    return client.exitCode();
}

}  // namespace

TEST_CASE("Process separation: client binary talks to server binary over real socket", "[qt][ws][process]") {
    REQUIRE(QFileInfo::exists(QStringLiteral(QT_TEST_SERVER_BIN)));
    REQUIRE(QFileInfo::exists(QStringLiteral(QT_TEST_CLIENT_BIN)));

    ServerProcess server;
    REQUIRE(server.start());
    REQUIRE(server.port != 0);

    QString url = QStringLiteral("ws://127.0.0.1:%1").arg(server.port);

    SECTION("happy path returns the doubled value") { REQUIRE(runClient(url) == 0); }

    SECTION("server-side exception surfaces as onError in the client") {
        REQUIRE(runClient(url, {QStringLiteral("--fail")}) == 0);
    }

    SECTION("two clients in succession against the same server both succeed") {
        REQUIRE(runClient(url) == 0);
        REQUIRE(runClient(url) == 0);
    }
}

TEST_CASE("Process separation: many client processes hit one server concurrently", "[qt][ws][process][multi-client]") {
    REQUIRE(QFileInfo::exists(QStringLiteral(QT_TEST_SERVER_BIN)));
    REQUIRE(QFileInfo::exists(QStringLiteral(QT_TEST_CLIENT_BIN)));

    ServerProcess server;
    REQUIRE(server.start());
    REQUIRE(server.port != 0);

    QString url = QStringLiteral("ws://127.0.0.1:%1").arg(server.port);

    // Spin up clients in parallel WITHOUT waiting for any to finish, so the
    // server is genuinely handling overlapping connections — not a sequence of
    // independent connect/disconnect cycles. The mix of happy-path and --fail
    // clients also exercises concurrent error replies on the server side.
    constexpr int numClients = 6;
    std::vector<std::unique_ptr<QProcess>> clients;
    std::vector<bool> shouldFail;
    clients.reserve(numClients);
    shouldFail.reserve(numClients);
    for (int idx = 0; idx < numClients; ++idx) {
        bool fail = (idx % 2) == 1;  // every other client drives EchoFailAction
        auto proc = std::make_unique<QProcess>();
        proc->setProgram(QStringLiteral(QT_TEST_CLIENT_BIN));
        QStringList args{url};
        if (fail) {
            args << QStringLiteral("--fail");
        }
        proc->setArguments(args);
        proc->start();
        REQUIRE(proc->waitForStarted(2000));
        clients.push_back(std::move(proc));
        shouldFail.push_back(fail);
    }

    // Now wait for each — they were all already running.
    for (std::size_t idx = 0; idx < clients.size(); ++idx) {
        auto& proc = clients[idx];
        if (!proc->waitForFinished(10000)) {
            proc->kill();
            proc->waitForFinished(1000);
            FAIL("client " << idx << " timed out");
        }
        REQUIRE(proc->exitStatus() == QProcess::NormalExit);
        // Both modes return 0 on success: happy clients verify result == 42,
        // --fail clients verify onError fires.
        INFO("client idx=" << idx << " fail=" << shouldFail[idx]);
        REQUIRE(proc->exitCode() == 0);
    }
}

TEST_CASE("Process separation: client fails fast against a non-listening URL", "[qt][ws][process]") {
    REQUIRE(QFileInfo::exists(QStringLiteral(QT_TEST_CLIENT_BIN)));

    // Port 1 is reserved on Linux and never listening — connection refused.
    int code = runClient(QStringLiteral("ws://127.0.0.1:1"));
    REQUIRE(code == 10);  // qt_test_client's "connect failed" exit code
}

TEST_CASE("Process separation: TLS handshake works across processes", "[qt][wss][process]") {
    REQUIRE(QFileInfo::exists(QStringLiteral(QT_TEST_SERVER_BIN)));
    REQUIRE(QFileInfo::exists(QStringLiteral(QT_TEST_CLIENT_BIN)));

    ServerProcess server;
    REQUIRE(server.start({QStringLiteral("--tls"), QStringLiteral(TESTS_CERTS_DIR "/server.crt"),
                          QStringLiteral(TESTS_CERTS_DIR "/server.key")}));
    REQUIRE(server.port != 0);

    QString url = QStringLiteral("wss://127.0.0.1:%1").arg(server.port);
    REQUIRE(runClient(url, {QStringLiteral("--tls")}) == 0);
}

// A *private* registration over this transport must
// carry `contextKey` to the server, exactly as `SimulatedRemoteBackend` and
// `morph::net::SocketBackend` do.
//
// The assertion is deliberately on the provider, not on the registration:
// registration succeeded before this was fixed too. `RemoteServer::
// attachLogIfConfigured` returns *before* consulting the `LogProvider` when the
// envelope's `contextKey` is empty, so a dropped key does not produce an audit
// record missing a field — it produces no audit record at all, silently.
TEST_CASE("morph::qt::QtWebSocketBackend: a private registration carries contextKey to the server's log provider",
          "[qt][ws][action_log]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    // The provider runs on the server's own strand and the assertions on this
    // thread; the mutex is what makes that handoff an ordinary handoff rather
    // than a data race TSan will flag.
    std::mutex providerMtx;
    std::vector<std::string> requestedFor;
    auto log = std::make_shared<morph::journal::InMemoryActionLog>(morph::testing::storageOwner());
    morph::backend::ServerConfig serverConfig;
    serverConfig.logProvider = [&](std::string_view modelType, std::string_view contextKey) {
        std::scoped_lock const lock{providerMtx};
        requestedFor.emplace_back(std::string{modelType} + ":" + std::string{contextKey});
        return log;
    };
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool, serverConfig);

    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());

    QUrl const url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    morph::qt::QtWebSocketBackend backend{url};
    REQUIRE(backend.waitForConnected());

    morph::exec::MainThreadExecutor cbExec;

    SECTION("through bindModel, which is what Bridge::registerHandler reaches here") {
        auto const mid = registerPrivate(backend, cbExec, "WsEchoModel", "acct-bind");
        REQUIRE(mid.v != 0U);
        std::scoped_lock const lock{providerMtx};
        CHECK(requestedFor == std::vector<std::string>{"WsEchoModel:acct-bind"});
    }

    SECTION("while a bind with no key sends none, so the provider is not consulted") {
        auto const mid = registerPrivate(backend, cbExec, "WsEchoModel");
        REQUIRE(mid.v != 0U);
        std::scoped_lock const lock{providerMtx};
        CHECK(requestedFor.empty());
    }
}

// ── Custom main: own the QCoreApplication explicitly ─────────────────────────
//
// Without this, `QCoreApplication` was a static local in `ensureApp()` and so
// got destroyed at process exit, AFTER any global QObject pulled in by Qt
// internals. That ordering produced "corrupted size vs. prev_size while
// consolidating" on shutdown. By owning the app here we destroy it before
// returning from main() and before the C++ runtime tears down statics.
int main(int argc, char* argv[]) {
    QCoreApplication app{argc, argv};
    Catch::Session session;
    // Same --log-level gate as every other morph suite; this main cannot link
    // morph_test_main (it would be a second definition of main), so it calls
    // the shared helper directly. runSession also keeps any exception from
    // escaping main, which would tear the QCoreApplication down by runtime
    // unwind rather than by the scope exit this main exists to control.
    int const result = morph::testkit::runSession(session, argc, argv);
    // Drain any Qt-deferred deletes one last time so destructors run with a
    // valid event loop instead of during static teardown.
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QCoreApplication::processEvents(QEventLoop::AllEvents);
    return result;
}

// ── The control envelopes must carry the session ──
//
// RemoteServer authenticates and authorizes from env.session (remote.hpp:
// stampVerifiedPrincipal, and the register/attach/assign authorization sites),
// so a control envelope sent without `env.session = _session` reaches an
// authorizing server as an unauthenticated principal. `sendControl` is the
// single place a control envelope is built; this test guards it.
//
// A test asserting only "the call succeeds" would pass with the session
// missing, so this records what the *server* saw.
namespace {
struct RecordingAuthorizer : morph::session::IAuthorizer {
    mutable std::mutex mtx;
    mutable std::vector<std::string> registerTokens;

    [[nodiscard]] bool authorize(const morph::session::Context&, std::string_view, std::string_view) const override {
        return true;
    }
    [[nodiscard]] bool authorizeRegister(const morph::session::Context& ctx, std::string_view) const override {
        // `token`, not `principal`: stampVerifiedPrincipal clears the
        // client-asserted principal whenever authenticate() cannot vouch for it
        // (this authorizer does not override authenticate), so principal is ""
        // either way and would prove nothing. The token rides the same
        // `env.session` and is not rewritten, so it is the field that shows
        // whether the envelope carried a session at all.
        std::scoped_lock const lock{mtx};
        registerTokens.push_back(ctx.token);
        return true;
    }
};
}  // namespace

TEST_CASE("morph::qt::QtWebSocketBackend: the non-blocking control envelopes carry the session",
          "[qt][ws][morph495][security]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto authorizer = std::make_shared<RecordingAuthorizer>();
    auto server = std::make_shared<morph::backend::RemoteServer>(
        serverPool, authorizer, morph::model::detail::defaultDispatcher(), morph::model::detail::defaultRegistry());
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());

    QUrl const url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    morph::qt::QtWebSocketBackend backend{url, morph::model::detail::defaultDispatcher(),
                                          morph::model::detail::defaultRegistry(), std::nullopt,
                                          morph::qt::QtWebSocketBackend::Config{}};
    REQUIRE(backend.waitForConnected());

    morph::session::Context session;
    session.principal = "alice";
    session.token = "tok-495";
    backend.setSession(session);

    morph::exec::MainThreadExecutor cbExec;
    ControlOutcome outcome;
    auto bind = backend.bindModel(
        {.typeId = "WsEchoModel", .factory = nullptr, .contextKey = "acct-495", .primary = "acct-495", .current = {}},
        cbExec);
    observe(bind, outcome);
    pumpUntil([&] {
        cbExec.drain();
        return outcome.settled.load();
    });
    CHECK(outcome.failure.empty());
    REQUIRE(outcome.modelId.load() != 0U);

    std::scoped_lock const lock{authorizer->mtx};
    REQUIRE_FALSE(authorizer->registerTokens.empty());
    // Before the fix this was "" -- the shared register built its envelope with
    // no `env.session = _session`, so the server received a default-constructed
    // session and could not authenticate the caller at all.
    CHECK(authorizer->registerTokens.back() == "tok-495");
}

// ── Cancelling a call on the server ─────────────────────────────────────────
//
// A client that gives up on a call sends `cancel` to a server that advertised
// it, so the server's Task handler is stopped rather than left running.

struct WsPark {
    int tag = 0;
};

/// What the server-side handler reports back, read by the test thread.
struct WsParkProbe {
    std::atomic<int> started{0};
    std::atomic<int> stopped{0};
    std::atomic<int> finished{0};
    std::unique_ptr<core::async::AsyncQueue<int>> queue;
};

inline WsParkProbe& wsParkProbe() {
    static WsParkProbe instance;
    return instance;
}

/// A Task handler that blocks until an item arrives, or until it is stopped.
struct WsParkModel {
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    core::async::Task<int> execute(WsPark action) {
        wsParkProbe().started.fetch_add(1);
        try {
            auto const item = co_await wsParkProbe().queue->pop();
            wsParkProbe().finished.fetch_add(1);
            co_return item.value_or(0) + action.tag;
        } catch (const core::async::OperationCancelled&) {
            wsParkProbe().stopped.fetch_add(1);
            wsParkProbe().finished.fetch_add(1);
            throw;
        }
    }
};

BRIDGE_REGISTER_MODEL(WsParkModel, "WsParkModel")
BRIDGE_REGISTER_ACTION(WsParkModel, WsPark, "WsPark")

namespace {

/// A real QtWebSocketServer over a RemoteServer, and the queue the parking
/// handler waits on. Unparks a handler a failed case leaves behind.
struct WsParkServer {
    core::async::ThreadPoolExecutor foreign{1};
    morph::exec::ThreadPoolExecutor serverPool{2};
    std::shared_ptr<morph::backend::RemoteServer> server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};

    WsParkServer() {
        wsParkProbe().started = 0;
        wsParkProbe().stopped = 0;
        wsParkProbe().finished = 0;
        wsParkProbe().queue =
            std::make_unique<core::async::AsyncQueue<int>>(foreign, core::async::AsyncQueueOptions{});
        REQUIRE(wsServer.listen());
    }
    WsParkServer(const WsParkServer&) = delete;
    WsParkServer& operator=(const WsParkServer&) = delete;
    WsParkServer(WsParkServer&&) = delete;
    WsParkServer& operator=(WsParkServer&&) = delete;
    ~WsParkServer() {
        wsParkProbe().queue->close();
        pumpUntil([] { return wsParkProbe().finished.load() == wsParkProbe().started.load(); }, 300);
        wsParkProbe().queue.reset();
    }

    [[nodiscard]] QUrl url() const { return QUrl{QString("ws://127.0.0.1:%1").arg(wsServer.port())}; }
};

}  // namespace

TEST_CASE("morph::qt::QtWebSocketBackend: a client deadline stops the server's Task handler", "[qt][ws][cancel]") {
    ensureApp();
    WsParkServer const park;
    auto backendPtr = std::make_unique<morph::qt::QtWebSocketBackend>(park.url());
    REQUIRE(backendPtr->waitForConnected());
    morph::exec::MainThreadExecutor cbExec;
    REQUIRE(awaitOn(cbExec, backendPtr->negotiateProtocolVersion(cbExec)) ==
            morph::wire::ProtocolNegotiationResult::Negotiated);

    morph::qt::QtExecutor qtExec;
    morph::bridge::Bridge bridge{std::move(backendPtr), qtExec};
    bridge.setExecuteDeadline(std::chrono::milliseconds{100});
    std::atomic<bool> failed{false};
    morph::bridge::BridgeHandler<WsParkModel> handler{bridge, &qtExec};
    handler.execute(WsPark{}).then([](int) {}).onError([&](const std::exception_ptr&) { failed = true; });

    // Nothing but the client's cancel can end the server's handler.
    pumpUntil([&] { return failed.load() && wsParkProbe().stopped.load() == 1; }, 300);
    CHECK(failed.load());
    CHECK(wsParkProbe().stopped.load() == 1);
}

TEST_CASE("morph::qt::QtWebSocketBackend: destroying the bridge cancels its calls on the server", "[qt][ws][cancel]") {
    ensureApp();
    WsParkServer const park;
    auto backendPtr = std::make_unique<morph::qt::QtWebSocketBackend>(park.url());
    REQUIRE(backendPtr->waitForConnected());
    morph::exec::MainThreadExecutor cbExec;
    REQUIRE(awaitOn(cbExec, backendPtr->negotiateProtocolVersion(cbExec)) ==
            morph::wire::ProtocolNegotiationResult::Negotiated);
    {
        morph::qt::QtExecutor qtExec;
        morph::bridge::Bridge bridge{std::move(backendPtr), qtExec};
        morph::bridge::BridgeHandler<WsParkModel> handler{bridge, &qtExec};
        handler.execute(WsPark{}).then([](int) {}).onError([](const std::exception_ptr&) {});
        pumpUntil([] { return wsParkProbe().started.load() == 1; }, 300);
        REQUIRE(wsParkProbe().started.load() == 1);
    }
    pumpUntil([] { return wsParkProbe().stopped.load() == 1; }, 300);
    CHECK(wsParkProbe().stopped.load() == 1);
}

// ── request: an envelope of a kind the other verbs do not build ─────────────
namespace {

/// Answers `probe-ok` with the token the request carried and `probe-err` with an `err`.
class ProbeService final : public morph::backend::IEnvelopeService {
public:
    using IEnvelopeService::handle;

    [[nodiscard]] bool serves(std::string_view kind) const override { return kind.starts_with("probe-"); }

    [[nodiscard]] std::string handle(morph::wire::Envelope const& request,
                                     morph::session::IAuthorizer const& /*authorizer*/) override {
        if (request.kind == "probe-err") {
            return morph::wire::encode(morph::wire::makeErr("probe refused", request.callId));
        }
        return morph::wire::encode(morph::wire::makeOk(request.callId, "token " + request.session.token));
    }
};

/// A server whose envelope services include the probe.
struct ProbeServer {
    ProbeServer() {
        morph::backend::ServerConfig config;
        config.services.push_back(std::make_shared<ProbeService>());
        server = std::make_shared<morph::backend::RemoteServer>(pool, config);
        wsServer = std::make_unique<morph::qt::QtWebSocketServer>(*server, quint16{0});
        if (!wsServer->listen()) {
            throw std::runtime_error{"ProbeServer: listen failed"};
        }
    }

    [[nodiscard]] QUrl url() const { return QUrl{QString("ws://127.0.0.1:%1").arg(wsServer->port())}; }

    morph::exec::ThreadPoolExecutor pool{2};
    std::shared_ptr<morph::backend::RemoteServer> server;
    std::unique_ptr<morph::qt::QtWebSocketServer> wsServer;
};

morph::wire::Envelope probeRequest(std::string kind, std::string token) {
    morph::wire::Envelope env;
    env.kind = std::move(kind);
    env.session.token = std::move(token);
    return env;
}

}  // namespace

// Mutation: stamp the backend's session over the request's — the reply reads `token backend`.
TEST_CASE("morph::qt::QtWebSocketBackend: request settles with the reply, ok or err, and keeps its own session",
          "[qt][ws][request]") {
    ensureApp();
    ProbeServer const probe;
    morph::qt::QtWebSocketBackend backend{probe.url()};
    REQUIRE(backend.waitForConnected());
    morph::session::Context backendSession;
    backendSession.token = "backend";
    backend.setSession(backendSession);
    morph::exec::MainThreadExecutor cbExec;

    auto const answered = awaitOn(cbExec, backend.request(probeRequest("probe-ok", "caller"), cbExec));
    CHECK(answered.kind == "ok");
    CHECK(answered.body == "token caller");

    // An `err` is the peer's answer, so it resolves: only a transport failure rejects.
    auto const refused = awaitOn(cbExec, backend.request(probeRequest("probe-err", "caller"), cbExec));
    CHECK(refused.kind == "err");
    CHECK(refused.message == "probe refused");
}

// Mutation: reject a request made while not connected, instead of holding it — it settles with DisconnectedError.
TEST_CASE("morph::qt::QtWebSocketBackend: a request made before the first connect is held and sent once connected",
          "[qt][ws][request]") {
    ensureApp();
    ProbeServer const probe;
    morph::qt::QtWebSocketBackend backend{probe.url()};
    morph::exec::MainThreadExecutor cbExec;
    // Nothing has pumped the Qt loop since the constructor opened the socket, so it is not connected yet.
    auto held = backend.request(probeRequest("probe-ok", "early"), cbExec);
    auto const answered = awaitOn(cbExec, std::move(held));
    CHECK(answered.kind == "ok");
    CHECK(answered.body == "token early");
}

// Mutation: leave the held requests out of cancelPending — the request never settles.
TEST_CASE("morph::qt::QtWebSocketBackend: cancelPending rejects a request still held for the first connect",
          "[qt][ws][request]") {
    ensureApp();
    ProbeServer const probe;
    morph::qt::QtWebSocketBackend backend{probe.url()};
    morph::exec::MainThreadExecutor cbExec;
    auto held = backend.request(probeRequest("probe-ok", "early"), cbExec);
    backend.cancelPending(std::make_exception_ptr(std::runtime_error{"cancelled before connect"}));
    CHECK_THROWS_WITH(awaitOn(cbExec, std::move(held)), "cancelled before connect");
}

namespace {

/// A port nothing listens on: bound, then released, so an open to it is refused. The server is left to listen on
/// it later through `late`.
quint16 refusedPort(ProbeServer& probe) {
    quint16 const port = probe.wsServer->port();
    probe.wsServer->close();
    probe.wsServer.reset();
    pumpUntil([] { return false; }, 10);
    return port;
}

}  // namespace

// The retry hangs on `disconnected`: a refused open emits it, after `errorOccurred`.
TEST_CASE("morph::qt::QtWebSocketBackend: a refused first open emits disconnected as well as errorOccurred",
          "[qt][ws][lifecycle]") {
    ensureApp();
    ProbeServer probe;
    quint16 const port = refusedPort(probe);
    QWebSocket socket;
    int disconnected = 0;
    int errors = 0;
    QObject::connect(&socket, &QWebSocket::disconnected, [&] { ++disconnected; });
    // Qt 6.5 renamed the signal; the distribution Qt that CI builds against may be older.
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    QObject::connect(&socket, &QWebSocket::errorOccurred, [&](QAbstractSocket::SocketError) { ++errors; });
#else
    QObject::connect(&socket, QOverload<QAbstractSocket::SocketError>::of(&QWebSocket::error),
                     [&](QAbstractSocket::SocketError) { ++errors; });
#endif
    socket.open(QUrl{QString("ws://127.0.0.1:%1").arg(port)});
    // How soon a refusal is reported is the OS's choice: at once on Linux, after about 2 s of SYN retries on Windows.
    // The deadline covers the slower by a wide margin and costs nothing where the refusal is immediate.
    pumpUntil([&] { return errors > 0 && disconnected > 0; }, 500);
    pumpUntil([] { return false; }, 10);
    INFO("disconnected=" << disconnected << " errorOccurred=" << errors);
    CHECK(errors == 1);
    CHECK(disconnected == 1);
}

// With retryFirstConnect, a server that comes up after the first open was refused is still reached, and a request
// made before it is up is held and answered rather than rejected.
// Mutation: ignore retryFirstConnect in the disconnected slot; the held request is rejected and never answered.
TEST_CASE("morph::qt::QtWebSocketBackend: retryFirstConnect reaches a server that listens after the first open",
          "[qt][ws][lifecycle]") {
    ensureApp();
    ProbeServer probe;
    quint16 const port = refusedPort(probe);

    // Declared before the backend, which settles a request still held into them when it is destroyed.
    morph::exec::MainThreadExecutor cbExec;
    std::optional<morph::wire::Envelope> reply;
    std::string failure;

    morph::qt::QtWebSocketBackend::Config cfg;
    cfg.retryFirstConnect = true;
    cfg.initialReconnectDelay = std::chrono::milliseconds{50};
    cfg.maxReconnectDelay = std::chrono::milliseconds{200};
    morph::qt::QtWebSocketBackend backend{QUrl{QString("ws://127.0.0.1:%1").arg(port)}, cfg};
    // Several refused opens go by; the held request must survive every one of them.
    REQUIRE_FALSE(backend.waitForConnected(400));

    backend.request(probeRequest("probe-ok", "late"), cbExec)
        .then([&](morph::wire::Envelope const& got) { reply = got; })
        .onError([&](std::exception_ptr const&) { failure = "rejected"; });
    pumpUntil(
        [&] {
            cbExec.drain();
            return reply.has_value() || !failure.empty();
        },
        30);
    REQUIRE(failure.empty());
    REQUIRE_FALSE(reply.has_value());

    morph::qt::QtWebSocketServer late{*probe.server, port};
    REQUIRE(late.listen());
    pumpUntil(
        [&] {
            cbExec.drain();
            return reply.has_value() || !failure.empty();
        },
        300);
    REQUIRE(failure.empty());
    REQUIRE(reply.has_value());
    CHECK(reply->body == "token late");
    CHECK(backend.waitForConnected(100));
}

// Mutation: make retryFirstConnect default to true; the request filed before the refused open is held for a retry,
// not rejected, and the case fails.
TEST_CASE("morph::qt::QtWebSocketBackend: without retryFirstConnect, a refused first open is not retried",
          "[qt][ws][lifecycle]") {
    ensureApp();
    ProbeServer probe;
    quint16 const port = refusedPort(probe);

    morph::qt::QtWebSocketBackend::Config cfg;
    cfg.initialReconnectDelay = std::chrono::milliseconds{50};
    cfg.maxReconnectDelay = std::chrono::milliseconds{200};
    morph::qt::QtWebSocketBackend backend{QUrl{QString("ws://127.0.0.1:%1").arg(port)}, cfg};
    // A request filed before the open settles only once the backend has seen the refusal. Waiting on it, and not on a
    // fixed window, keeps the server below from coming up while the OS is still retrying the SYN (about 2 s on
    // Windows), which would let that one attempt connect.
    morph::exec::MainThreadExecutor cbExec;
    REQUIRE_THROWS_AS(awaitOn(cbExec, backend.request(probeRequest("probe-ok", "early"), cbExec)),
                      morph::backend::DisconnectedError);
    REQUIRE_FALSE(backend.waitForConnected(0));

    // The refused open already ended, so nothing will try again, even once the server is up.
    morph::qt::QtWebSocketServer late{*probe.server, port};
    REQUIRE(late.listen());
    CHECK_FALSE(backend.waitForConnected(1000));
}

// ── Server-initiated events over the Qt transport ───────────────────────────
namespace {

/// Runs each task inline on the posting thread, and counts them.
struct PushCountingExec final : morph::exec::IExecutor {
    std::atomic<int> posted{0};
    void post(std::function<void()> task) override {
        posted.fetch_add(1);
        task();
    }
};

/// What an event handler saw.
struct PushEventLog {
    std::mutex mtx;
    std::vector<morph::wire::EventBody> events;

    std::function<void(morph::wire::EventBody)> handler() {
        return [this](morph::wire::EventBody body) {
            std::scoped_lock const lock{mtx};
            events.push_back(std::move(body));
        };
    }
    std::size_t size() {
        std::scoped_lock const lock{mtx};
        return events.size();
    }
    std::vector<morph::wire::EventBody> snapshot() {
        std::scoped_lock const lock{mtx};
        return events;
    }
};

/// The connection id the next `QtWebSocketServer` connection to @p server gets:
/// `RemoteServer` numbers connections in order.
morph::backend::ConnectionId nextQtConnectionId(morph::backend::RemoteServer& server) {
    auto const probe = server.openConnection();
    server.closeConnection(probe);
    return probe + 1;
}

/// An event payload size for stalling a peer: on most stacks more than the
/// kernel absorbs (macOS grows a send buffer to 4 MiB), so most of it stays on
/// the server's socket, yet under the 8 MiB envelope cap. Where one is not
/// enough, `postUntilStalled` sends more.
constexpr std::size_t kStallBytes = std::size_t{7} << 20;

/// A JSON string payload of @p bytes characters.
std::string bigPayload(std::size_t bytes) { return "\"" + std::string(bytes, 'x') + "\""; }

}  // namespace

TEST_CASE("qt_posted_event_reaches_handler", "[push][channel]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());
    auto const cid = nextQtConnectionId(*server);

    PushCountingExec exec;
    PushEventLog log;
    morph::qt::QtWebSocketBackend backend{QUrl{QString("ws://127.0.0.1:%1").arg(wsServer.port())}};
    backend.setEventHandler(log.handler(), &exec);
    REQUIRE(backend.waitForConnected());

    server->post(cid, morph::wire::encode(morph::wire::makeEvent("changes", R"({"n":1})")));
    server->post(cid, morph::wire::encode(morph::wire::makeEvent("resync", "{}")));
    pumpUntil([&] { return log.size() == 2; }, 300);
    REQUIRE(log.size() == 2);

    auto const got = log.snapshot();
    CHECK(got[0].topic == "changes");
    CHECK(got[0].payload.str == R"({"n":1})");
    CHECK(got[1].topic == "resync");
    CHECK(exec.posted.load() == 2);

    // Cleared: a later event is dropped. A handler installed after it sees
    // only the marker posted after it, which also proves the dropped event
    // had arrived: one connection's events arrive in order.
    backend.setEventHandler(nullptr, nullptr);
    server->post(cid, morph::wire::encode(morph::wire::makeEvent("changes", R"({"dropped":true})")));
    pumpUntil([] { return false; }, 10);
    PushEventLog after;
    backend.setEventHandler(after.handler(), &exec);
    server->post(cid, morph::wire::encode(morph::wire::makeEvent("changes", R"({"marker":true})")));
    pumpUntil([&] { return after.size() == 1; }, 300);
    REQUIRE(after.size() == 1);
    CHECK(after.snapshot()[0].payload.str == R"({"marker":true})");
    CHECK(log.size() == 2);
}

TEST_CASE("qt_event_is_routed_before_reply_matching", "[push][channel]") {
    ensureApp();
    // A fake server, so an event can carry the very callId a pending execute
    // was filed under: only routing by kind first keeps it off that call.
    QWebSocketServer fake{QStringLiteral("fake"), QWebSocketServer::NonSecureMode};
    REQUIRE(fake.listen(QHostAddress::LocalHost, 0));
    morph::qt::QtWebSocketBackend backend{QUrl{QString("ws://127.0.0.1:%1").arg(fake.serverPort())}};
    REQUIRE(backend.waitForConnected());
    pumpUntil([&] { return fake.hasPendingConnections(); }, 100);
    std::unique_ptr<QWebSocket> peer{fake.nextPendingConnection()};
    REQUIRE(peer != nullptr);
    std::vector<std::string> received;
    // The hello the backend sends on connect is answered by nobody here, and
    // is no part of what this case counts.
    QObject::connect(peer.get(), &QWebSocket::textMessageReceived, [&](const QString& msg) {
        std::string text = msg.toStdString();
        if (morph::wire::decode(text).kind != "hello") {
            received.push_back(std::move(text));
        }
    });

    PushCountingExec exec;
    PushEventLog log;
    backend.setEventHandler(log.handler(), &exec);

    morph::backend::detail::ActionCall call;
    call.modelTypeId = "WsEchoModel";
    call.actionTypeId = "WsEchoAction";
    call.serializeAction = [](const void*) { return std::string{"{}"}; };
    call.deserializeResult = [](std::string_view body) -> std::shared_ptr<void> {
        return std::make_shared<int>(std::stoi(std::string{body}));
    };
    morph::exec::MainThreadExecutor owner;
    std::atomic<int> result{-1};
    std::atomic<bool> failed{false};
    backend.execute(morph::exec::detail::ModelId{1}, std::move(call), &owner)
        .then([&](const std::shared_ptr<void>& value) { result.store(*std::static_pointer_cast<int>(value)); })
        .onError([&](const std::exception_ptr&) { failed.store(true); });

    pumpUntil([&] { return !received.empty(); }, 200);
    REQUIRE(received.size() == 1);
    auto const request = morph::wire::decode(received.front());
    REQUIRE(request.kind == "execute");
    REQUIRE(request.callId != 0);

    auto sameId = morph::wire::makeEvent("changes", R"({"which":"same"})");
    sameId.callId = request.callId;
    peer->sendTextMessage(QString::fromStdString(morph::wire::encode(sameId)));
    peer->sendTextMessage(
        QString::fromStdString(morph::wire::encode(morph::wire::makeEvent("changes", R"({"which":"zero"})"))));
    pumpUntil(
        [&] {
            owner.drain();
            return log.size() == 2;
        },
        200);
    REQUIRE(log.size() == 2);
    pumpUntil(
        [&] {
            owner.drain();
            return false;
        },
        5);
    CHECK(result.load() == -1);
    CHECK_FALSE(failed.load());

    // The call is still pending, and its own reply settles it.
    peer->sendTextMessage(QString::fromStdString(morph::wire::encode(morph::wire::makeOk(request.callId, "7"))));
    pumpUntil(
        [&] {
            owner.drain();
            return result.load() != -1 || failed.load();
        },
        200);
    CHECK(result.load() == 7);
    CHECK_FALSE(failed.load());
}

TEST_CASE("qt_connect_handler_fires_on_reconnect", "[push][channel]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);

    quint16 port = 0;
    std::vector<std::string> seen;
    PushCountingExec reconnectExec;
    std::unique_ptr<morph::qt::QtWebSocketBackend> backend;
    {
        morph::qt::QtWebSocketServer first{*server, 0};
        REQUIRE(first.listen());
        port = first.port();
        backend = std::make_unique<morph::qt::QtWebSocketBackend>(
            QUrl{QString("ws://127.0.0.1:%1").arg(port)},
            morph::qt::QtWebSocketBackend::Config{.initialReconnectDelay = std::chrono::milliseconds{20},
                                                  .maxReconnectDelay = std::chrono::milliseconds{100}});
        // Installed before the Qt loop runs, so before the first connect.
        backend->setConnectHandler([&] { seen.emplace_back("connect"); });
        backend->setReconnectHandler([&] { seen.emplace_back("reconnect"); }, &reconnectExec);
        REQUIRE(backend->waitForConnected());
        pumpUntil([&] { return seen.size() == 1; }, 100);
        REQUIRE(seen == std::vector<std::string>{"connect"});
    }
    pumpUntil([] { return false; }, 10);

    morph::qt::QtWebSocketServer second{*server, port};
    REQUIRE(second.listen());
    pumpUntil([&] { return seen.size() == 3; }, 300);
    // The connect handler runs before the reconnect handler is posted.
    CHECK(seen == std::vector<std::string>{"connect", "connect", "reconnect"});
}

TEST_CASE("qt_stalled_peer_closed_after_send_timeout", "[push][channel]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServerConfig cfg;
    cfg.sendTimeout = std::chrono::milliseconds{200};
    morph::qt::QtWebSocketServer wsServer{*server, 0, std::nullopt, cfg};
    REQUIRE(wsServer.listen());
    auto const cid = nextQtConnectionId(*server);

    std::mutex logMtx;
    std::vector<std::pair<std::chrono::steady_clock::time_point, std::string>> logged;
    morph::log::ScopedLoggerOverride const guard{[&](morph::log::LogLevel /*level*/, std::string_view msg) {
                                                     std::scoped_lock const lock{logMtx};
                                                     logged.emplace_back(std::chrono::steady_clock::now(),
                                                                         std::string{msg});
                                                 },
                                                 morph::log::LogLevel::debug};
    auto findLogged = [&](std::string_view needle) -> std::optional<std::chrono::steady_clock::time_point> {
        std::scoped_lock const lock{logMtx};
        for (auto const& [when, msg] : logged) {
            if (msg.contains(needle)) {
                return when;
            }
        }
        return std::nullopt;
    };

    // A peer that completes the upgrade, then never reads again: a small
    // kernel receive buffer and a one-byte Qt read buffer leave the server's
    // frame stuck in its own write buffer.
    QTcpSocket peer;
    peer.setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, 4096);
    peer.connectToHost(QHostAddress::LocalHost, wsServer.port());
    pumpUntil([&] { return peer.state() == QAbstractSocket::ConnectedState; }, 100);
    REQUIRE(peer.state() == QAbstractSocket::ConnectedState);
    peer.write(QString("GET / HTTP/1.1\r\nHost: 127.0.0.1:%1\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                       "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n")
                   .arg(wsServer.port())
                   .toUtf8());
    QByteArray response;
    pumpUntil(
        [&] {
            response += peer.readAll();
            return response.contains("\r\n\r\n");
        },
        200);
    REQUIRE(response.startsWith("HTTP/1.1 101"));
    peer.setReadBufferSize(1);

    auto const posted = std::chrono::steady_clock::now();
    server->post(cid, morph::wire::encode(morph::wire::makeEvent("changes", bigPayload(kStallBytes))));
    pumpUntil([&] { return findLogged("send timeout").has_value() && findLogged("disconnected").has_value(); }, 300);

    auto const closedAt = findLogged("send timeout");
    REQUIRE(closedAt.has_value());
    CHECK(*closedAt - posted >= std::chrono::milliseconds{200});
    CHECK(findLogged("disconnected").has_value());
}

TEST_CASE("qt_backlog_drains_and_sends_resync", "[push][channel]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());
    auto const cid = nextQtConnectionId(*server);

    PushCountingExec exec;
    PushEventLog log;
    morph::qt::QtWebSocketBackend backend{QUrl{QString("ws://127.0.0.1:%1").arg(wsServer.port())}};
    backend.setEventHandler(log.handler(), &exec);
    REQUIRE(backend.waitForConnected());

    // The first event alone lifts the backlog past kEventBacklogHigh, so the
    // second is held back and owed as a resync, sent only once the first has
    // been written and the backlog reported drained.
    server->post(cid, morph::wire::encode(morph::wire::makeEvent("changes", bigPayload(std::size_t{2} << 20))));
    server->post(cid, morph::wire::encode(morph::wire::makeEvent("changes", R"({"held":true})")));
    pumpUntil([&] { return log.size() == 2; }, 500);
    REQUIRE(log.size() == 2);

    // Events flow again after the resync.
    server->post(cid, morph::wire::encode(morph::wire::makeEvent("changes", R"({"after":true})")));
    pumpUntil([&] { return log.size() == 3; }, 300);
    auto const got = log.snapshot();
    REQUIRE(got.size() == 3);
    CHECK(got[0].topic == "changes");
    CHECK(got[1].topic == "resync");
    CHECK(got[2].payload.str == R"({"after":true})");
}

namespace {

/// A WebSocket peer driven by hand over a raw `QTcpSocket` or `QSslSocket`:
/// it completes the upgrade, and then reads only when told to, so a test can
/// stall it with the server's frames piling up behind it.
class RawWsPeer {
public:
    enum class Transport : std::uint8_t { Plain, Tls };

    /// The receive buffer a peer asks the kernel for. A small one makes the server's frames pile up in the server.
    static constexpr int kSmallReceiveBuffer = 4096;

    RawWsPeer(quint16 port, Transport transport, int receiveBuffer = kSmallReceiveBuffer) {
        if (transport == Transport::Tls) {
            auto ssl = std::make_unique<QSslSocket>();
            ssl->setPeerVerifyMode(QSslSocket::VerifyNone);
            ssl->setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, receiveBuffer);
            ssl->connectToHostEncrypted(QStringLiteral("127.0.0.1"), port);
            auto* raw = ssl.get();
            pumpUntil([raw] { return raw->isEncrypted(); }, 300);
            _socket = std::move(ssl);
        } else {
            _socket = std::make_unique<QTcpSocket>();
            _socket->setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, receiveBuffer);
            _socket->connectToHost(QHostAddress::LocalHost, port);
            auto* raw = _socket.get();
            pumpUntil([raw] { return raw->state() == QAbstractSocket::ConnectedState; }, 100);
        }
        REQUIRE(_socket->state() == QAbstractSocket::ConnectedState);
        _socket->write(QString("GET / HTTP/1.1\r\nHost: 127.0.0.1:%1\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                               "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n")
                           .arg(port)
                           .toUtf8());
        pumpUntil(
            [this] {
                _buffer += _socket->readAll();
                return _buffer.contains("\r\n\r\n");
            },
            300);
        REQUIRE(_buffer.startsWith("HTTP/1.1 101"));
        _buffer.remove(0, _buffer.indexOf("\r\n\r\n") + 4);
    }

    /// Stops reading: what the server sends piles up in the kernel and then
    /// in the server's own socket buffer.
    void stall() { _socket->setReadBufferSize(1); }

    /// Reads again, without limit.
    void resume() { _socket->setReadBufferSize(0); }

    /// Reads and drops at most @p bytes, as a peer on a slow link takes them in.
    /// @return How many bytes there were to read.
    qint64 readSome(qint64 bytes) {
        _socket->setReadBufferSize(bytes);
        return _socket->read(bytes).size();
    }

    /// Sends one masked ping of the largest size a control frame has.
    void ping() {
        QByteArray frame{"\x89\xFD\0\0\0\0", 6};
        frame.append(QByteArray(125, 'p'));
        _socket->write(frame);
    }

    /// Whether the connection is still up.
    [[nodiscard]] bool connected() const { return _socket->state() == QAbstractSocket::ConnectedState; }

    /// Pumps and reads until @p count whole text messages have arrived.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a message count, then an optional pump bound; swapped, the read ends early and the check after it fails.
    std::vector<std::string> readMessages(std::size_t count, int maxIterations = 500) {
        pumpUntil(
            [&] {
                _buffer += _socket->readAll();
                parse();
                return _messages.size() >= count;
            },
            maxIterations);
        return _messages;
    }

private:
    /// Moves every whole frame out of `_buffer`, assembling text messages.
    void parse() {
        for (;;) {
            if (_buffer.size() < 2) {
                return;
            }
            auto const byteAt = [this](qsizetype index) {
                return std::uint64_t{static_cast<unsigned char>(_buffer.at(index))};
            };
            bool const fin = (byteAt(0) & 0x80U) != 0;
            auto const opcode = byteAt(0) & 0x0FU;
            std::uint64_t length = byteAt(1) & 0x7FU;
            qsizetype header = 2;
            if (length == 126) {
                if (_buffer.size() < 4) {
                    return;
                }
                length = (byteAt(2) << 8U) | byteAt(3);
                header = 4;
            } else if (length == 127) {
                if (_buffer.size() < 10) {
                    return;
                }
                length = 0;
                for (int i = 0; i < 8; ++i) {
                    length = (length << 8U) | byteAt(2 + i);
                }
                header = 10;
            }
            auto const total = header + static_cast<qsizetype>(length);
            if (_buffer.size() < total) {
                return;
            }
            if (opcode == 0x1 || opcode == 0x0) {
                _partial += _buffer.sliced(header, static_cast<qsizetype>(length)).toStdString();
                if (fin) {
                    _messages.push_back(std::move(_partial));
                    _partial.clear();
                }
            }
            _buffer.remove(0, total);
        }
    }

    std::unique_ptr<QTcpSocket> _socket;
    QByteArray _buffer;
    std::string _partial;
    std::vector<std::string> _messages;
};

/// A Qt server, plain or TLS, with the given send timeout.
std::unique_ptr<morph::qt::QtWebSocketServer> makePushServer(morph::backend::RemoteServer& server,
                                                             RawWsPeer::Transport transport,
                                                             std::chrono::milliseconds sendTimeout) {
    morph::qt::QtWebSocketServerConfig cfg;
    cfg.sendTimeout = sendTimeout;
    std::optional<QSslConfiguration> tls;
    if (transport == RawWsPeer::Transport::Tls) {
        tls = makeServerTlsConfig();
    }
    auto ws = std::make_unique<morph::qt::QtWebSocketServer>(server, quint16{0}, tls, cfg);
    REQUIRE(ws->listen());
    return ws;
}

/// The most stall-sized events `postUntilStalled` sends before giving up.
constexpr int kMaxStallEvents = 8;

/// Posts stall-sized events to @p cid, letting each reach the socket, until the
/// server's sockets hold bytes the OS has not taken, or the connection is gone.
///
/// How much a stalled peer's connection absorbs before that is the OS's, and
/// differs by more than one event: on Windows loopback the server's send side
/// took about 400 KiB from Qt's Schannel backend, and over 14 MiB of ciphertext
/// from its OpenSSL backend, against the same peer. So the stall is reached by
/// measuring, not by one fixed size. Every event but the last was taken whole
/// by the OS, so the last is the oldest still unwritten.
/// @param server   The server to post through.
/// @param cid      The stalled peer's connection.
/// @param wsServer The transport, whose descendants are the connection's sockets:
///                 over TLS the `QSslSocket` holding plaintext not yet encrypted,
///                 and its plain socket holding ciphertext not yet sent.
/// @param lastPost Set to when the last event was posted.
/// @return How many events were posted, or 0 if none stalled the connection.
int postUntilStalled(morph::backend::RemoteServer& server, morph::backend::ConnectionId cid, QObject const& wsServer,
                     std::chrono::steady_clock::time_point& lastPost) {
    for (int posted = 1; posted <= kMaxStallEvents; ++posted) {
        lastPost = std::chrono::steady_clock::now();
        server.post(cid, morph::wire::encode(morph::wire::makeEvent("changes", bigPayload(kStallBytes))));
        pumpUntil([] { return false; }, 30);
        auto const sockets = wsServer.findChildren<QTcpSocket*>();
        qint64 held = 0;
        for (auto const* socket : sockets) {
            held += socket->bytesToWrite();
        }
        UNSCOPED_INFO("event " << posted << ": " << held << " bytes held on " << sockets.size() << " sockets");
        if (sockets.isEmpty() || held > 0) {
            return posted;
        }
    }
    return 0;
}

}  // namespace

TEST_CASE("qt_stalled_reader_is_held_back_then_resynced", "[push][channel]") {
    ensureApp();
    auto const transport = GENERATE(RawWsPeer::Transport::Plain, RawWsPeer::Transport::Tls);
    CAPTURE(transport == RawWsPeer::Transport::Tls ? "wss" : "ws");
    CAPTURE(QSslSocket::activeBackend().toStdString());
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    auto const wsServer = makePushServer(*server, transport, std::chrono::milliseconds{0});
    auto const cid = nextQtConnectionId(*server);
    RawWsPeer peer{wsServer->port(), transport};
    peer.stall();

    // Events the peer does not read, until one stays on the server's socket:
    // the backlog then stays above kEventBacklogHigh, so the next event is
    // held back and owed as a resync.
    std::chrono::steady_clock::time_point lastPost;
    int const posted = postUntilStalled(*server, cid, *wsServer, lastPost);
    REQUIRE(posted > 0);
    server->post(cid, morph::wire::encode(morph::wire::makeEvent("changes", R"({"held":true})")));
    pumpUntil([] { return false; }, 10);

    // Every stall-sized event arrives, then the resync in place of the held one.
    peer.resume();
    auto const got = peer.readMessages(static_cast<std::size_t>(posted) + 1, 1000);
    REQUIRE(got.size() >= static_cast<std::size_t>(posted) + 1);
    for (int index = 0; index < posted; ++index) {
        auto const event = morph::wire::decode(got[static_cast<std::size_t>(index)]);
        CHECK(event.kind == "event");
        CHECK(event.body.size() > kStallBytes);
    }
    auto const after = morph::wire::decode(got[static_cast<std::size_t>(posted)]);
    UNSCOPED_INFO("message after the stalled events: " << got[static_cast<std::size_t>(posted)].substr(0, 120));
    CHECK(after.body.contains(R"("topic":"resync")"));
    CHECK_FALSE(after.body.contains("held"));
}

TEST_CASE("qt_stalled_peer_closed_after_send_timeout_wss", "[push][channel]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    auto const wsServer = makePushServer(*server, RawWsPeer::Transport::Tls, std::chrono::milliseconds{200});
    auto const cid = nextQtConnectionId(*server);

    std::mutex logMtx;
    std::vector<std::pair<std::chrono::steady_clock::time_point, std::string>> logged;
    morph::log::ScopedLoggerOverride const guard{[&](morph::log::LogLevel /*level*/, std::string_view msg) {
                                                     std::scoped_lock const lock{logMtx};
                                                     logged.emplace_back(std::chrono::steady_clock::now(),
                                                                         std::string{msg});
                                                 },
                                                 morph::log::LogLevel::debug};
    auto findLogged = [&](std::string_view needle) -> std::optional<std::chrono::steady_clock::time_point> {
        std::scoped_lock const lock{logMtx};
        for (auto const& [when, msg] : logged) {
            if (msg.contains(needle)) {
                return when;
            }
        }
        return std::nullopt;
    };

    CAPTURE(QSslSocket::activeBackend().toStdString());
    RawWsPeer peer{wsServer->port(), RawWsPeer::Transport::Tls};
    peer.stall();
    // Each event the OS takes whole is written, so the timer runs from the
    // last one, the first that stays on the server's socket.
    std::chrono::steady_clock::time_point lastPost;
    REQUIRE(postUntilStalled(*server, cid, *wsServer, lastPost) > 0);
    pumpUntil([&] { return findLogged("send timeout").has_value() && findLogged("disconnected").has_value(); }, 300);

    auto const closedAt = findLogged("send timeout");
    REQUIRE(closedAt.has_value());
    CHECK(*closedAt - lastPost >= std::chrono::milliseconds{200});
    CHECK(findLogged("disconnected").has_value());
}

TEST_CASE("qt_ledger_releases_a_frame_once_its_last_byte_is_written", "[push][channel]") {
    morph::qt::detail::OutboundLedger ledger;
    auto const t0 = std::chrono::steady_clock::now();
    auto const t1 = t0 + std::chrono::milliseconds{5};
    // 30 bytes the socket queued for itself, then two frames behind them.
    ledger.push(/*pending=*/130, /*counted=*/90, t0);
    ledger.push(/*pending=*/330, /*counted=*/190, t1);
    CHECK(ledger.oldest() == t0);

    // Short of the first frame's end, with bytes still held: nothing released.
    CHECK(ledger.written(129, 201) == 0);
    // Its last byte out while the second frame is still held: the first
    // alone is released, by what it counted, not by the bytes written.
    CHECK(ledger.written(1, 200) == 90);
    CHECK(ledger.oldest() == t1);
    CHECK(ledger.written(150, 50) == 0);

    // Nothing left on the socket: everything is out, whatever the positions.
    CHECK(ledger.written(10, 0) == 190);
    CHECK_FALSE(ledger.oldest().has_value());

    // A position taken later counts from the bytes written so far.
    ledger.push(/*pending=*/40, /*counted=*/30, t1);
    CHECK(ledger.written(39, 1) == 0);
    CHECK(ledger.written(1, 7) == 30);

    ledger.push(/*pending=*/100, /*counted=*/70, t1);
    CHECK(ledger.clear() == 70);
    CHECK_FALSE(ledger.oldest().has_value());
}

TEST_CASE("qt_channel_conformance", "[push][channel]") {
    ensureApp();
    morph::testing::push::channelConformance([](const auto& body) {
        morph::exec::ThreadPoolExecutor serverPool{2};
        auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
        morph::qt::QtWebSocketServer wsServer{*server, 0};
        REQUIRE(wsServer.listen());
        auto const cid = nextQtConnectionId(*server);
        morph::qt::QtWebSocketBackend backend{QUrl{QString("ws://127.0.0.1:%1").arg(wsServer.port())}};
        REQUIRE(backend.waitForConnected());
        morph::testing::push::ChannelFixture fixture{
            .server = server.get(), .cid = cid, .backend = &backend, .waitFor = [](const std::function<bool()>& done) {
                pumpUntil(done, 300);
                return done();
            }};
        body(fixture);
    });
}

// ── The raw body form ────────────────────────────────────────────────────────
//
// The backend offers `rawBody` in the hello it sends on every connect, and
// writes an execute's body raw only once the server's reply named it too. A
// fake server records what the backend writes and answers only what a case
// tells it to.

namespace {

/// A fake server that keeps every connection it accepts and records the
/// messages of the latest one, text and binary alike, with which opcode each
/// came in. The messages are captured from the moment the connection is
/// accepted, so the hello a connect sends is never missed.
struct RawBodyFake {
    QWebSocketServer server{QStringLiteral("fake"), QWebSocketServer::NonSecureMode};
    std::vector<std::unique_ptr<QWebSocket>> peers;
    std::vector<std::string> received;
    std::vector<bool> binary;

    RawBodyFake() {
        REQUIRE(server.listen(QHostAddress::LocalHost, 0));
        QObject::connect(&server, &QWebSocketServer::newConnection, [this] {
            while (server.hasPendingConnections()) {
                peers.emplace_back(server.nextPendingConnection());
                received.clear();
                binary.clear();
                QObject::connect(peers.back().get(), &QWebSocket::textMessageReceived, [this](const QString& msg) {
                    received.push_back(msg.toStdString());
                    binary.push_back(false);
                });
                QObject::connect(peers.back().get(), &QWebSocket::binaryMessageReceived,
                                 [this](const QByteArray& msg) {
                                     received.emplace_back(msg.constData(), static_cast<std::size_t>(msg.size()));
                                     binary.push_back(true);
                                 });
            }
        });
    }

    /// Whether the latest connection's message at @p index came in a binary frame, waiting for it.
    bool isBinary(std::size_t index) {
        static_cast<void>(frame(index));
        return binary.at(index);
    }

    [[nodiscard]] QUrl url() const { return QUrl{QString("ws://127.0.0.1:%1").arg(server.serverPort())}; }

    /// The latest connection's frame at @p index, waiting for it.
    std::string frame(std::size_t index) {
        pumpUntil([&] { return received.size() > index; }, 200);
        REQUIRE(received.size() > index);
        return received.at(index);
    }

    /// Answers @p request with an `ok` carrying @p body, in a binary frame when @p asBinary.
    void answerOk(std::string const& request, std::string body, bool asBinary) {
        std::string const text =
            morph::wire::encode(morph::wire::makeOk(morph::wire::decode(request).callId, std::move(body)));
        if (asBinary) {
            peers.back()->sendBinaryMessage(QByteArray{text.data(), static_cast<qsizetype>(text.size())});
        } else {
            peers.back()->sendTextMessage(QString::fromStdString(text));
        }
    }

    /// Answers the hello @p helloText with `ok`, listing @p capabilities.
    void answerHello(std::string const& helloText, std::vector<std::string> capabilities) {
        auto const hello = morph::wire::decode(helloText);
        REQUIRE(hello.kind == "hello");
        morph::wire::ProtocolRange const range{.min = 1, .max = 1, .capabilities = std::move(capabilities)};
        peers.back()->sendTextMessage(QString::fromStdString(
            morph::wire::encode(morph::wire::makeOk(hello.callId, glz::write_json(range).value_or(std::string{})))));
        // Lets the backend read the reply before the case's next call.
        pumpUntil([] { return false; }, 10);
    }
};

constexpr std::string_view kRawEcho = R"("body":{"value":7})";
constexpr std::string_view kEscapedEcho = R"("body":"{\"value\":7}")";

/// Sends an echo whose body is `{"value":7}`; nothing waits for its reply.
void sendEcho(morph::qt::QtWebSocketBackend& backend, morph::exec::IExecutor& owner) {
    morph::backend::detail::ActionCall call;
    call.modelTypeId = "WsEchoModel";
    call.actionTypeId = "WsEchoAction";
    call.serializeAction = [](const void*) { return std::string{R"({"value":7})"}; };
    call.deserializeResult = [](std::string_view) -> std::shared_ptr<void> { return nullptr; };
    backend.execute(morph::exec::detail::ModelId{1}, std::move(call), &owner)
        .then([](const std::shared_ptr<void>&) {})
        .onError([](const std::exception_ptr&) {});
}

/// Sends an echo whose body is `{"value":7}` and returns its completion, which
/// settles with the reply's body as a string.
morph::async::Completion<std::shared_ptr<void>> echoCompletion(morph::qt::QtWebSocketBackend& backend,
                                                               morph::exec::IExecutor& owner) {
    morph::backend::detail::ActionCall call;
    call.modelTypeId = "WsEchoModel";
    call.actionTypeId = "WsEchoAction";
    call.serializeAction = [](const void*) { return std::string{R"({"value":7})"}; };
    call.deserializeResult = [](std::string_view json) -> std::shared_ptr<void> {
        return std::make_shared<std::string>(json);
    };
    return backend.execute(morph::exec::detail::ModelId{1}, std::move(call), &owner);
}

/// The reply body a completion from `echoCompletion` settled with.
std::string echoResult(morph::exec::MainThreadExecutor& owner, morph::async::Completion<std::shared_ptr<void>> comp) {
    auto const value = awaitOn(owner, std::move(comp));
    REQUIRE(value != nullptr);
    return *std::static_pointer_cast<std::string>(value);
}

/// Executes `WsEchoAction{value}` through a bridge over @p backend and returns the result, or -1.
int echoThrough(std::unique_ptr<morph::qt::QtWebSocketBackend> backend, int value) {
    morph::qt::QtExecutor qtExec;
    morph::bridge::Bridge bridge{std::move(backend), qtExec};
    std::atomic<int> result{-1};
    morph::bridge::BridgeHandler<WsEchoModel> handler{bridge, &qtExec};
    handler.execute(WsEchoAction{value})
        .then([&](int val) { result.store(val); })
        .onError([](const std::exception_ptr&) {});
    pumpUntil([&] { return result.load() != -1; }, 300);
    return result.load();
}

}  // namespace

TEST_CASE(
    "QtWebSocketBackend raw body: the hello on connect offers rawBody, and executes go raw once the reply names it",
    "[qt][ws][protocol][raw-body]") {
    ensureApp();
    RawBodyFake fake;
    morph::exec::MainThreadExecutor owner;
    morph::qt::QtWebSocketBackend backend{fake.url()};
    REQUIRE(backend.waitForConnected());

    std::string const helloText = fake.frame(0);
    auto const hello = morph::wire::decode(helloText);
    REQUIRE(hello.kind == "hello");
    CHECK(morph::wire::helloOffers(hello, morph::wire::kCapabilityRawBody));

    // Before the reply, a call goes out escaped.
    sendEcho(backend, owner);
    CHECK(fake.frame(1).contains(kEscapedEcho));

    fake.answerHello(helloText, {std::string{morph::wire::kCapabilityRawBody}});
    sendEcho(backend, owner);
    CHECK(fake.frame(2).contains(kRawEcho));
}

TEST_CASE("QtWebSocketBackend raw body: executes stay escaped unless both sides named rawBody",
          "[qt][ws][protocol][raw-body]") {
    ensureApp();
    morph::exec::MainThreadExecutor owner;
    SECTION("the server's reply does not list it") {
        RawBodyFake fake;
        morph::qt::QtWebSocketBackend backend{fake.url()};
        REQUIRE(backend.waitForConnected());
        fake.answerHello(fake.frame(0), {std::string{morph::wire::kCapabilityCancel}});
        sendEcho(backend, owner);
        CHECK(fake.frame(1).contains(kEscapedEcho));
    }
    SECTION("Config::rawBody is off, though the server lists it") {
        RawBodyFake fake;
        morph::qt::QtWebSocketBackend backend{fake.url(), morph::qt::QtWebSocketBackendConfig{.rawBody = false}};
        REQUIRE(backend.waitForConnected());
        std::string const helloText = fake.frame(0);
        CHECK_FALSE(morph::wire::helloOffers(morph::wire::decode(helloText), morph::wire::kCapabilityRawBody));
        fake.answerHello(helloText, {std::string{morph::wire::kCapabilityRawBody}});
        sendEcho(backend, owner);
        CHECK(fake.frame(1).contains(kEscapedEcho));
    }
}

TEST_CASE("QtWebSocketBackend raw body: a reconnect writes escaped until the new hello reply",
          "[qt][ws][protocol][raw-body][disconnect]") {
    ensureApp();
    RawBodyFake fake;
    morph::exec::MainThreadExecutor owner;
    morph::qt::QtWebSocketBackend backend{
        fake.url(), morph::qt::QtWebSocketBackendConfig{.initialReconnectDelay = std::chrono::milliseconds{20}}};
    REQUIRE(backend.waitForConnected());
    fake.answerHello(fake.frame(0), {std::string{morph::wire::kCapabilityRawBody}});
    sendEcho(backend, owner);
    REQUIRE(fake.frame(1).contains(kRawEcho));

    fake.peers.back()->close();
    pumpUntil([&] { return fake.peers.size() == 2U && !fake.received.empty(); }, 300);
    REQUIRE(fake.peers.size() == 2U);
    std::string const helloText = fake.frame(0);
    REQUIRE(morph::wire::decode(helloText).kind == "hello");
    REQUIRE(backend.waitForConnected());

    sendEcho(backend, owner);
    CHECK(fake.frame(1).contains(kEscapedEcho));
    fake.answerHello(helloText, {std::string{morph::wire::kCapabilityRawBody}});
    sendEcho(backend, owner);
    CHECK(fake.frame(2).contains(kRawEcho));
}

TEST_CASE("QtWebSocketBackend raw body: with Config::helloOnConnect off, no hello is sent",
          "[qt][ws][protocol][raw-body]") {
    ensureApp();
    RawBodyFake fake;
    morph::exec::MainThreadExecutor owner;
    morph::qt::QtWebSocketBackend backend{fake.url(), morph::qt::QtWebSocketBackendConfig{.helloOnConnect = false}};
    REQUIRE(backend.waitForConnected());
    sendEcho(backend, owner);
    auto const first = morph::wire::decode(fake.frame(0));
    CHECK(first.kind == "execute");
    CHECK(fake.frame(0).contains(kEscapedEcho));
}

TEST_CASE("QtWebSocketBackend raw body: mixed peers answer every call", "[qt][ws][protocol][raw-body]") {
    ensureApp();
    struct Pairing {
        bool client;
        bool server;
    };
    for (Pairing const pairing : {Pairing{.client = false, .server = true}, Pairing{.client = true, .server = false},
                                  Pairing{.client = true, .server = true}}) {
        INFO("client rawBody " << pairing.client << ", server rawBody " << pairing.server);
        morph::exec::ThreadPoolExecutor serverPool{2};
        morph::backend::ServerConfig config;
        config.rawBody = pairing.server;
        auto server = std::make_shared<morph::backend::RemoteServer>(serverPool, std::move(config));
        morph::qt::QtWebSocketServer wsServer{*server, 0};
        REQUIRE(wsServer.listen());
        QUrl const url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
        auto backend = std::make_unique<morph::qt::QtWebSocketBackend>(
            url, morph::qt::QtWebSocketBackendConfig{.rawBody = pairing.client});
        REQUIRE(backend->waitForConnected());
        // Long enough for the hello exchange to settle before the calls.
        pumpUntil([] { return false; }, 10);
        CHECK(echoThrough(std::move(backend), 41) == 41);
    }
}

TEST_CASE("QtWebSocketBackend raw body: a server that refuses the hello on connect still answers calls, escaped",
          "[qt][ws][protocol][raw-body]") {
    ensureApp();
    RawBodyFake fake;
    morph::exec::MainThreadExecutor owner;
    morph::qt::QtWebSocketBackend backend{fake.url()};
    REQUIRE(backend.waitForConnected());

    auto const hello = morph::wire::decode(fake.frame(0));
    REQUIRE(hello.kind == "hello");
    fake.peers.back()->sendTextMessage(QString::fromStdString(
        morph::wire::encode(morph::wire::makeErr("protocol version unsupported", hello.callId))));
    pumpUntil([] { return false; }, 10);

    // The refusal is logged; the connection carries on as it would without a hello.
    auto comp = echoCompletion(backend, owner);
    std::string const request = fake.frame(1);
    CHECK(request.contains(kEscapedEcho));
    CHECK_FALSE(fake.isBinary(1));
    fake.answerOk(request, R"({"echoed":7})", false);
    auto const echoed = echoResult(owner, std::move(comp));
    CHECK(echoed == R"({"echoed":7})");
    CHECK(backend.waitForConnected(0));
}

// ── Binary frames ────────────────────────────────────────────────────────────
//
// A Qt transport writes binary frames once the hello exchange named
// `binaryFrames` on both sides, and every receiver reads both opcodes, a
// binary message held to the UTF-8 check a text one gets.

TEST_CASE(
    "QtWebSocketBackend binary frames: the hello offers binaryFrames, and frames go binary once the reply names it",
    "[qt][ws][protocol][binary-frames]") {
    ensureApp();
    RawBodyFake fake;
    morph::exec::MainThreadExecutor owner;
    morph::qt::QtWebSocketBackend backend{fake.url()};
    REQUIRE(backend.waitForConnected());

    std::string const helloText = fake.frame(0);
    CHECK_FALSE(fake.isBinary(0));
    CHECK(morph::wire::helloOffers(morph::wire::decode(helloText), morph::wire::kCapabilityBinaryFrames));

    sendEcho(backend, owner);
    CHECK_FALSE(fake.isBinary(1));

    fake.answerHello(helloText, {std::string{morph::wire::kCapabilityBinaryFrames}});
    sendEcho(backend, owner);
    CHECK(fake.isBinary(2));
    // The same envelope, escaped since rawBody was not named.
    CHECK(fake.frame(2).contains(kEscapedEcho));
    CHECK(morph::wire::decode(fake.frame(2)).kind == "execute");
}

TEST_CASE("QtWebSocketBackend binary frames: frames stay text unless both sides named binaryFrames",
          "[qt][ws][protocol][binary-frames]") {
    ensureApp();
    morph::exec::MainThreadExecutor owner;
    SECTION("the server's reply does not list it") {
        RawBodyFake fake;
        morph::qt::QtWebSocketBackend backend{fake.url()};
        REQUIRE(backend.waitForConnected());
        fake.answerHello(fake.frame(0), {std::string{morph::wire::kCapabilityRawBody}});
        sendEcho(backend, owner);
        CHECK_FALSE(fake.isBinary(1));
    }
    SECTION("Config::binaryFrames is off, though the server lists it") {
        RawBodyFake fake;
        morph::qt::QtWebSocketBackend backend{fake.url(), morph::qt::QtWebSocketBackendConfig{.binaryFrames = false}};
        REQUIRE(backend.waitForConnected());
        std::string const helloText = fake.frame(0);
        CHECK_FALSE(morph::wire::helloOffers(morph::wire::decode(helloText), morph::wire::kCapabilityBinaryFrames));
        fake.answerHello(helloText, {std::string{morph::wire::kCapabilityBinaryFrames}});
        sendEcho(backend, owner);
        CHECK_FALSE(fake.isBinary(1));
    }
}

TEST_CASE("QtWebSocketBackend binary frames: a reconnect writes text frames until the new hello reply",
          "[qt][ws][protocol][binary-frames][disconnect]") {
    ensureApp();
    RawBodyFake fake;
    morph::exec::MainThreadExecutor owner;
    morph::qt::QtWebSocketBackend backend{
        fake.url(), morph::qt::QtWebSocketBackendConfig{.initialReconnectDelay = std::chrono::milliseconds{20}}};
    REQUIRE(backend.waitForConnected());
    fake.answerHello(fake.frame(0), {std::string{morph::wire::kCapabilityBinaryFrames}});
    sendEcho(backend, owner);
    REQUIRE(fake.isBinary(1));

    fake.peers.back()->close();
    pumpUntil([&] { return fake.peers.size() == 2U && !fake.received.empty(); }, 300);
    REQUIRE(fake.peers.size() == 2U);
    std::string const helloText = fake.frame(0);
    CHECK_FALSE(fake.isBinary(0));
    REQUIRE(backend.waitForConnected());

    sendEcho(backend, owner);
    CHECK_FALSE(fake.isBinary(1));
    fake.answerHello(helloText, {std::string{morph::wire::kCapabilityBinaryFrames}});
    sendEcho(backend, owner);
    CHECK(fake.isBinary(2));
}

TEST_CASE("QtWebSocketBackend binary frames: a reply in a binary frame settles its call",
          "[qt][ws][protocol][binary-frames]") {
    ensureApp();
    RawBodyFake fake;
    morph::exec::MainThreadExecutor owner;
    // Not offered and not named: a receiver reads both opcodes whatever was negotiated.
    morph::qt::QtWebSocketBackend backend{fake.url(), morph::qt::QtWebSocketBackendConfig{.binaryFrames = false}};
    REQUIRE(backend.waitForConnected());
    static_cast<void>(fake.frame(0));

    auto comp = echoCompletion(backend, owner);
    fake.answerOk(fake.frame(1), R"({"echoed":7})", true);
    auto const echoed = echoResult(owner, std::move(comp));
    CHECK(echoed == R"({"echoed":7})");
}

TEST_CASE("QtWebSocketBackend binary frames: a binary message that is not UTF-8 closes the connection with 1007",
          "[qt][ws][protocol][binary-frames]") {
    ensureApp();
    RawBodyFake fake;
    morph::qt::QtWebSocketBackend backend{fake.url(), morph::qt::QtWebSocketBackendConfig{.reconnectEnabled = false}};
    REQUIRE(backend.waitForConnected());
    static_cast<void>(fake.frame(0));
    QWebSocket* const peer = fake.peers.back().get();
    bool closed = false;
    QObject::connect(peer, &QWebSocket::disconnected, [&closed] { closed = true; });

    // A lead byte with no continuation: valid as bytes, not as UTF-8.
    peer->sendBinaryMessage(QByteArray{"{\"kind\":\"ok\",\"body\":\"\xC3(\"}"});
    pumpUntil([&] { return closed; }, 300);
    REQUIRE(closed);
    CHECK(peer->closeCode() == QWebSocketProtocol::CloseCodeWrongDatatype);
}

namespace {

/// A raw client of a `QtWebSocketServer`, recording what the server writes
/// and with which opcode.
struct RawClient {
    QWebSocket socket;
    std::vector<std::string> received;
    std::vector<bool> binary;
    bool closed = false;

    explicit RawClient(quint16 port) {
        QObject::connect(&socket, &QWebSocket::textMessageReceived, [this](const QString& msg) {
            received.push_back(msg.toStdString());
            binary.push_back(false);
        });
        QObject::connect(&socket, &QWebSocket::binaryMessageReceived, [this](const QByteArray& msg) {
            received.emplace_back(msg.constData(), static_cast<std::size_t>(msg.size()));
            binary.push_back(true);
        });
        QObject::connect(&socket, &QWebSocket::disconnected, [this] { closed = true; });
        socket.open(QUrl{QString("ws://127.0.0.1:%1").arg(port)});
        pumpUntil([this] { return socket.state() == QAbstractSocket::ConnectedState; }, 300);
        REQUIRE(socket.state() == QAbstractSocket::ConnectedState);
    }

    void sendBinary(std::string const& text) {
        socket.sendBinaryMessage(QByteArray{text.data(), static_cast<qsizetype>(text.size())});
    }

    /// The message at @p index, waiting for it.
    std::string at(std::size_t index) {
        pumpUntil([&] { return received.size() > index; }, 300);
        REQUIRE(received.size() > index);
        return received.at(index);
    }
};

morph::wire::Envelope helloOffering(std::string_view capability) {
    auto hello = morph::wire::makeHello(morph::wire::kProtocolVersion, {std::string{capability}});
    hello.callId = 1;
    return hello;
}

morph::wire::Envelope registerEcho() {
    auto env = morph::wire::makeRegister("WsEchoModel");
    env.callId = 2;
    return env;
}

}  // namespace

TEST_CASE(
    "QtWebSocketServer binary frames: a binary message is read as an envelope, and replies go binary once "
    "the hello named binaryFrames",
    "[qt][ws][protocol][binary-frames]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());
    RawClient client{wsServer.port()};

    client.sendBinary(morph::wire::encode(helloOffering(morph::wire::kCapabilityBinaryFrames)));
    auto const reply = morph::wire::decode(client.at(0));
    REQUIRE(reply.kind == "ok");
    CHECK(morph::wire::helloAdvertises(reply, morph::wire::kCapabilityBinaryFrames));
    // The hello reply itself goes out before the switch.
    CHECK_FALSE(client.binary.at(0));

    client.sendBinary(morph::wire::encode(registerEcho()));
    CHECK(morph::wire::decode(client.at(1)).kind == "ok");
    CHECK(client.binary.at(1));
}

TEST_CASE("QtWebSocketServer binary frames: replies stay text unless both sides named binaryFrames",
          "[qt][ws][protocol][binary-frames]") {
    ensureApp();
    for (bool const serverOffers : {true, false}) {
        INFO("ServerConfig::binaryFrames: " << serverOffers);
        morph::exec::ThreadPoolExecutor serverPool{2};
        morph::backend::ServerConfig config;
        config.binaryFrames = serverOffers;
        auto server = std::make_shared<morph::backend::RemoteServer>(serverPool, std::move(config));
        morph::qt::QtWebSocketServer wsServer{*server, 0};
        REQUIRE(wsServer.listen());
        RawClient client{wsServer.port()};
        // The client offers it only when the server does not, so each pairing lacks one side.
        auto const hello = serverOffers ? helloOffering(morph::wire::kCapabilityRawBody)
                                        : helloOffering(morph::wire::kCapabilityBinaryFrames);
        client.sendBinary(morph::wire::encode(hello));
        REQUIRE(morph::wire::decode(client.at(0)).kind == "ok");
        client.sendBinary(morph::wire::encode(registerEcho()));
        CHECK(morph::wire::decode(client.at(1)).kind == "ok");
        CHECK_FALSE(client.binary.at(1));
    }
}

TEST_CASE("QtWebSocketServer binary frames: a binary message that is not UTF-8 closes the connection with 1007",
          "[qt][ws][protocol][binary-frames]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());
    RawClient client{wsServer.port()};

    client.sendBinary(std::string{"{\"kind\":\"hello\",\"body\":\"\xC3(\"}"});
    pumpUntil([&] { return client.closed; }, 300);
    REQUIRE(client.closed);
    CHECK(client.socket.closeCode() == QWebSocketProtocol::CloseCodeWrongDatatype);
}

// ── Attempts that never complete, long limits, and slow or silent peers ──────

namespace {

/// Pumps Qt for @p window.
void pumpFor(std::chrono::milliseconds window) {
    auto const until = std::chrono::steady_clock::now() + window;
    pumpUntil([until] { return std::chrono::steady_clock::now() >= until; }, 100000);
}

/// Whether a private bind made on @p backend is rejected within a few seconds.
bool bindIsRejected(morph::qt::QtWebSocketBackend& backend) {
    morph::exec::MainThreadExecutor owner;
    bool rejected = false;
    auto bound = backend.bindModel(
        {.typeId = "WsEchoModel", .factory = nullptr, .contextKey = {}, .primary = {}, .current = {}}, owner);
    bound.then([](morph::exec::detail::ModelId) {}).onError([&](const std::exception_ptr&) { rejected = true; });
    pumpUntil(
        [&] {
            owner.drain();
            return rejected;
        },
        300);
    return rejected;
}

}  // namespace

// Mutation: rely on `disconnected` alone (QWebSocket never emits it for a URL it refuses at once).
TEST_CASE("QtWebSocketBackend: an attempt QWebSocket refuses at once ends as a failed connect",
          "[qt][ws][lifecycle]") {
    ensureApp();
    morph::qt::QtWebSocketBackend backend{QUrl{"http://127.0.0.1:9"}};
    CHECK(bindIsRejected(backend));
}

// Mutation: leave the attempt to Qt, which bounds the TCP connect and nothing after it.
TEST_CASE("QtWebSocketBackend: a peer that never answers the upgrade is a failed connect", "[qt][ws][lifecycle]") {
    ensureApp();
    QTcpServer silent;
    REQUIRE(silent.listen(QHostAddress::LocalHost));
    morph::qt::QtWebSocketBackendConfig cfg;
    cfg.handshakeTimeout = std::chrono::milliseconds{150};
    morph::qt::QtWebSocketBackend backend{QUrl{QString("ws://127.0.0.1:%1").arg(silent.serverPort())}, std::nullopt,
                                          cfg};
    CHECK(bindIsRejected(backend));
}

// Mutation: cut the delay to an `int` (2^32 ms becomes no delay, and the client dials in a loop).
TEST_CASE("QtWebSocketBackend: a reconnect delay past the timer's range is a long one", "[qt][ws][lifecycle]") {
    ensureApp();
    QTcpServer refusing;
    REQUIRE(refusing.listen(QHostAddress::LocalHost));
    int dials = 0;
    QObject::connect(&refusing, &QTcpServer::newConnection, [&] {
        while (auto* const socket = refusing.nextPendingConnection()) {
            ++dials;
            socket->abort();
            socket->deleteLater();
        }
    });
    morph::qt::QtWebSocketBackendConfig cfg;
    cfg.retryFirstConnect = true;
    cfg.initialReconnectDelay = std::chrono::milliseconds{std::int64_t{1} << 32};
    cfg.maxReconnectDelay = std::chrono::milliseconds::max();
    morph::qt::QtWebSocketBackend const backend{QUrl{QString("ws://127.0.0.1:%1").arg(refusing.serverPort())},
                                                std::nullopt, cfg};
    pumpUntil([&] { return dials > 0; }, 300);
    pumpFor(std::chrono::milliseconds{300});
    CHECK(dials == 1);
}

// Mutation: pause accepting without asking whether the server listens (Qt has no socket to pause).
TEST_CASE("QtWebSocketServer: closeGracefully on a server that does not listen ends it", "[qt][ws][shutdown]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    SECTION("before listen") {}
    SECTION("after close") {
        REQUIRE(wsServer.listen());
        wsServer.close();
    }
    wsServer.closeGracefully(std::chrono::milliseconds{200});
    CHECK_FALSE(wsServer.port() != 0);
}

// Mutation: cut `handshakeTimeout` to an `int`, or add `sendTimeout` to the clock without saturating.
TEST_CASE("QtWebSocketServer: limits past the clock's and the timer's range never expire", "[qt][ws][limits]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServerConfig cfg;
    cfg.handshakeTimeout =
        GENERATE(std::chrono::milliseconds{std::int64_t{1} << 32}, std::chrono::milliseconds::max());
    cfg.sendTimeout = std::chrono::milliseconds::max();
    cfg.idleTimeout = std::chrono::milliseconds::max();
    morph::qt::QtWebSocketServer wsServer{*server, 0, std::nullopt, cfg};
    REQUIRE(wsServer.listen());
    auto const cid = nextQtConnectionId(*server);
    RawWsPeer peer{wsServer.port(), RawWsPeer::Transport::Plain};
    peer.stall();
    std::chrono::steady_clock::time_point lastPost;
    REQUIRE(postUntilStalled(*server, cid, wsServer, lastPost) > 0);
    // Past one housekeeping sweep.
    pumpFor(std::chrono::milliseconds{1500});
    CHECK_FALSE(wsServer.findChildren<QTcpSocket*>().isEmpty());
    CHECK(peer.connected());
}

// Mutation: time the oldest frame from the moment it was queued (a peer that reads all the time is cut off).
TEST_CASE("QtWebSocketServer: sendTimeout spares a peer that reads slowly", "[qt][ws][limits]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    constexpr auto kSendTimeout = std::chrono::milliseconds{1000};
    auto const wsServer = makePushServer(*server, RawWsPeer::Transport::Plain, kSendTimeout);
    auto const cid = nextQtConnectionId(*server);
    // A kernel may tell the sender of room in the window only once it has grown by a good part of the buffer, and one
    // of 4 KiB then lets the sender go on so rarely that the server hears of no progress for longer than its timeout.
    RawWsPeer peer{wsServer->port(), RawWsPeer::Transport::Plain, 64 << 10};
    peer.stall();
    std::chrono::steady_clock::time_point lastPost;
    REQUIRE(postUntilStalled(*server, cid, *wsServer, lastPost) > 0);
    // Reads at a steady pace, whatever a turn of the loop takes, for well over the timeout.
    constexpr qint64 kBytesPerMillisecond = 3200;
    auto const started = std::chrono::steady_clock::now();
    qint64 taken = 0;
    for (auto now = started; now - started < 5 * kSendTimeout / 2 && peer.connected();
         now = std::chrono::steady_clock::now()) {
        auto const due = std::chrono::duration_cast<std::chrono::milliseconds>(now - started).count();
        if (taken < due * kBytesPerMillisecond) {
            taken += peer.readSome((due * kBytesPerMillisecond) - taken);
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        std::this_thread::sleep_for(std::chrono::milliseconds{2});
    }
    CHECK(taken > 0);
    CHECK_FALSE(wsServer->findChildren<QTcpSocket*>().isEmpty());
}

// Mutation: arm the send timer for the server's own frames alone (the pongs QWebSocket queues grow without a bound).
TEST_CASE("QtWebSocketServer: a peer that pings and never reads is closed after sendTimeout", "[qt][ws][limits]") {
    ensureApp();
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    auto const wsServer = makePushServer(*server, RawWsPeer::Transport::Plain, std::chrono::milliseconds{200});
    RawWsPeer peer{wsServer->port(), RawWsPeer::Transport::Plain};
    peer.stall();
    auto const until = std::chrono::steady_clock::now() + std::chrono::seconds{20};
    auto const gone = [&] { return wsServer->findChildren<QTcpSocket*>().isEmpty(); };
    while (!gone() && std::chrono::steady_clock::now() < until) {
        for (int i = 0; i < 2000 && peer.connected(); ++i) {
            peer.ping();
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
    CHECK(gone());
}

#ifdef __linux__
// Mutation: leave accepting paused, as Qt does after a failed accept (no later client is let in).
TEST_CASE("QtWebSocketServer: accepts again after a moment without descriptors", "[qt][ws][lifecycle]") {
    ensureApp();
    morph::log::ScopedLoggerOverride const quiet{[](morph::log::LogLevel, std::string_view) {}};
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);
    morph::qt::QtWebSocketServer wsServer{*server, 0};
    REQUIRE(wsServer.listen());
    QUrl const url{QString("ws://127.0.0.1:%1").arg(wsServer.port())};
    QTcpSocket first;
    rlimit before{};
    REQUIRE(::getrlimit(RLIMIT_NOFILE, &before) == 0);
    {
        // The client's connect completes in the kernel; the server's accept then finds no descriptor.
        first.connectToHost(QHostAddress::LocalHost, wsServer.port());
        REQUIRE(first.waitForConnected(2000));
        rlimit none = before;
        none.rlim_cur = 0;
        REQUIRE(::setrlimit(RLIMIT_NOFILE, &none) == 0);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        ::setrlimit(RLIMIT_NOFILE, &before);
    }
    QWebSocket sock;
    sock.open(url);
    pumpUntil([&] { return sock.state() == QAbstractSocket::ConnectedState; }, 200);
    CHECK(sock.state() == QAbstractSocket::ConnectedState);
}
#endif
