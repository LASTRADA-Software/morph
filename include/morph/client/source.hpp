// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "../core/backend.hpp"
#include "../core/bridge.hpp"
#include "../core/executor.hpp"
#include "../reactive/scheduler.hpp"
#include "../session/session.hpp"
#include "../ui/catalogue.hpp"
#include "../ui/confirming_dispatcher.hpp"
#include "../ui/document.hpp"
#include "../ui/frontend.hpp"
#include "../ui/interpreter.hpp"
#include "../ui/queueing_dispatcher.hpp"
#include "../ui/service.hpp"
#include "../ui/service_client.hpp"
#include "args.hpp"

/// @file
/// @brief Where the generic client's screens and models come from: a server (remote) or an application linked
///        in-process (local). Spec 4 §3.
///
/// Specified in `docs/spec/client/client.md`.

namespace morph::client {

/// @brief What a local application is set up with.
struct LocalSetup {
    /// @brief The database path, from `--db`; empty for the application's default.
    std::string db;
    /// @brief The development principal, from `--user`.
    std::string user;
};

/// @brief An application the client links and runs in-process.
struct LocalApp {
    /// @brief The name `--app` selects it by.
    std::string name;
    /// @brief Builds its bundle: the same function its server calls.
    std::function<std::expected<std::shared_ptr<ui::ServedBundle const>, ui::Refusal>()> bundle;
    /// @brief Run once before the first model call, with the client's options; empty for none.
    std::function<void(LocalSetup const&)> setUp;
    /// @brief The authorizer the application's own server checks requests with, for an in-process server to check
    ///        them the same way; empty for one that lets every request through. `makeLocalServer` calls it, which
    ///        a local MCP server and a test's simulated source run the application on.
    std::function<std::shared_ptr<session::IAuthorizer>()> serverAuthorizer;
    /// @brief The dispatcher its actions run through, in process: a `LocalSource`'s calls, schemas and evaluations,
    ///        and `makeLocalServer`'s server. Null for the process's (`model::detail::defaultDispatcher`), where
    ///        `BRIDGE_REGISTER_ACTION` registers. One of its own keeps what is registered on it, such as
    ///        `ui::registerTours`, from reaching any other source in the process.
    std::shared_ptr<model::detail::ActionDispatcher> dispatcher = nullptr;
    /// @brief The registry its models are made from, in process, on the same terms as `dispatcher`; null for the
    ///        process's (`model::detail::defaultRegistry`).
    std::shared_ptr<model::detail::ModelRegistryFactory> registry = nullptr;
};

/// @brief The in-process server for @p app: a `RemoteServer` whose services hold a `ui::UiService` over the
///        application's bundle, checked by the application's `serverAuthorizer` when it has one and by allow-all
///        otherwise, and running the application's `dispatcher` and `registry`. What a local MCP server and a
///        simulated test source run the application on. It does not run `setUp`, which stays the caller's.
/// @param app     The application. Its `dispatcher` and `registry` must outlive the server.
/// @param workers The pool the server's strands run on. Borrowed: it must outlive the server.
/// @param config  The server's other settings; the UI service is appended to its services.
/// @return The server, or why the bundle did not build.
[[nodiscard]] std::expected<std::shared_ptr<backend::RemoteServer>, std::string> makeLocalServer(
    LocalApp const& app, exec::IExecutor& workers, backend::ServerConfig config = {});

/// @brief The vocabularies the generic client speaks.
/// @return Their names: `ui/1` and the expression vocabulary.
[[nodiscard]] std::vector<std::string> clientVocabularies();

/// @brief The `ui-hello` the generic client opens with, and sends again on each poll: its vocabularies, and the
///        offer of server-sent events on the connection.
/// @return The request.
[[nodiscard]] ui::HelloRequest clientHello();

/// @brief An `AppSource` that also hands the shell what it mounts screens with, once it delivered a bundle.
///
/// Opened, it holds a bridge over its backend, owned by the context's executor, and the verified bundle with its
/// catalog. Everything it hands out is valid from a successful `ready` until `close`.
class Source : public ui::AppSource {
public:
    /// @brief Where the screens' model calls go.
    /// @return The dispatcher over the source's bridge.
    /// @throws std::logic_error before a bundle was delivered.
    [[nodiscard]] ui::Dispatcher& dispatcher();

    /// @brief Sets who answers the questions actions ask (`docs/spec/core/confirmations.md`). Without one a question
    ///        fails its call. Kept when the source is opened again.
    /// @param ask Asks a question, on the owner; empty for none.
    void setAsker(model::Asker ask);

    /// @brief The catalog facts the screens load with.
    /// @return The facts of the catalog reply; empty before a bundle was delivered.
    [[nodiscard]] ui::Catalog catalog() const;

    /// @brief The screens the principal may open, in catalog order: each catalog entry that is available or public
    ///        and whose document the bundle holds.
    /// @return Their ids.
    [[nodiscard]] std::vector<std::string> screens() const;

    /// @brief Whether the catalog marks @p screenId public: a screen served before sign-in, such as a login screen.
    /// @param screenId The screen.
    /// @return Whether it is listed and public.
    [[nodiscard]] bool isPublic(std::string_view screenId) const;

    /// @brief Opens the source: the transport, the bridge and the bundle, verified.
    /// @param context The running frontend's context.
    /// @param ready   Called once, on the owner, unless `close` comes first.
    void open(ui::AppContext& context, std::function<void(std::expected<ui::Bundle, ui::ConnectError>)> ready) final;

    /// @brief Refused: a switch between backends is the hosting layer's (spec 6 §9).
    /// @param backend Ignored.
    /// @param done    Called with the refusal.
    void switchBackend(ui::Backend backend, std::function<void(std::expected<void, std::string>)> done) final;

    /// @brief Drops a `ready` not yet delivered and releases the bridge, the transport and the bundle.
    void close() final;

    /// @brief Installs a sign-in (spec 6 §5): a session built from the current one with @p principal and @p token
    ///        replaced, carried by every later model call and UI-service request, then the catalog reloaded for it.
    ///        A change of principal rejects the mutations held offline, which the new one must not send.
    /// @param principal The principal the sign-in mutation answered.
    /// @param token     The session token it answered; empty when the source's server needs none, as in process.
    /// @param done      Called once, on the owner, once the catalog for the new session is current, with whether it
    ///                  loaded; not called after `close`.
    void signIn(std::string principal, std::string token, std::function<void(bool)> done);

    /// @brief Asks the server again which actions the session may run, and puts the answer into `catalogReply()`; an
    ///        ask while one is out is dropped, and so is an answer of a session replaced meanwhile.
    /// @param done Called once the list is the server's; not called when it did not arrive.
    void refreshPermitted(std::function<void()> done);

    /// @brief Ends the session: back to the principal before any sign-in, with no token, and the catalog reloaded
    ///        for it.
    /// @param done As `signIn`'s.
    void signOut(std::function<void(bool)> done);

    /// @brief The lookup a `DocumentScreenHost` takes (`DocumentScreenHostOptions::documents`), over the loaded
    ///        bundle: each screen the source lists, loaded against the current catalog facts the first time it is
    ///        asked for after a load, so a shell of an application's own mounts with the same source.
    /// @param onRefused Called with each document that does not load; may be empty.
    /// @return The lookup, valid while the source lives; it answers null for a screen the source does not list or
    ///         whose document does not load.
    [[nodiscard]] std::function<std::shared_ptr<ui::Document const>(std::string_view)> documents(
        std::function<void(ui::Refusal const&)> onRefused = {});

    /// @brief The bundle the catalog currently lists.
    /// @return It; null before a bundle was delivered.
    [[nodiscard]] ui::Bundle const* bundle() const noexcept { return _loaded ? &_loaded->bundle : nullptr; }

    /// @brief The message catalogues of the current bundle, loaded from its verified files.
    /// @return They; empty before a bundle was delivered. Their `problems()` list each catalogue that did not load.
    [[nodiscard]] ui::MessageCatalogues catalogues() const;

    /// @brief The texts the server sent (`ui-texts`) for the locale `textsLocale` names, as one catalogue, which a
    ///        shell reads before the bundle's own (`layeredProvider`).
    /// @return They; empty before any arrived, or when the server serves none. Their `problems()` hold why the last
    ///         request was refused, when it was refused for any reason but `kNoTextsReason` or a server that does not
    ///         know the kind.
    [[nodiscard]] ui::MessageCatalogues const& texts() const noexcept { return _texts; }

    /// @brief The locale the source asks the server's texts in: the session's, or `en`, the locale a session starts
    ///        in, while the session names none.
    /// @return The tag.
    [[nodiscard]] std::string textsLocale() const;

    /// @brief Makes @p locale the session's (`session::Context::locale`), so every later model call and UI-service
    ///        request carries it, the chat's turns included; and, when the source is open and its texts are for
    ///        another locale, asks the server for the texts in @p locale.
    /// @param locale The BCP 47 tag.
    /// @param loaded Called on the owner after a request for texts was answered and `texts()` reflects it: once for
    ///               this call's request, and again when a reconnect asks for texts whose request did not arrive;
    ///               not called when no request was needed, nor after `close`. Texts whose request did not arrive
    ///               are not held, so setting the same locale again asks again.
    void setLocale(std::string locale, std::function<void()> loaded);

    /// @brief The catalog for the current principal: its entries, what the principal may run, and the facts.
    /// @return It; null before a bundle was delivered.
    [[nodiscard]] ui::CatalogReply const* catalogReply() const noexcept {
        return _loaded ? &_loaded->catalog : nullptr;
    }

    /// @brief The `schemas` document of every model the catalog names, by model type, or why it did not arrive: what
    ///        the explorer lists each model's actions from.
    /// @return Them; empty before a bundle was delivered.
    [[nodiscard]] ui::SchemasByModel const& schemasByModel() const noexcept { return _byModel; }

    /// @brief The principal the source's session carries now.
    /// @return It; empty for none.
    [[nodiscard]] std::string const& principal() const noexcept { return _session.principal; }

    /// @brief The file side channel (`files/1`) over the source's exchange, carrying its session: what a screen's
    ///        `upload` and `download` move bytes through.
    /// @return It, or nothing before the source is open.
    [[nodiscard]] std::optional<ui::FileTransfer> files() const;

    /// @brief One step of development reload (spec 5 §12): sends `ui-hello`, and when the manifest digest changed,
    ///        fetches the changed bundle and the catalog for it. Nothing is sent while a poll is still in flight.
    /// @param changed Called on the owner once the changed bundle is current, with the ids of the documents it
    ///                changed; not called for an unchanged digest, a failed poll, or after `close`.
    void poll(std::function<void(std::vector<std::string> changed)> changed);

    /// @brief Adds a listener called on the owner after each successful connect, the first included. On a reconnect
    ///        the source first sends `ui-hello` again, so the new connection negotiates events, then calls the
    ///        listeners.
    /// @param listener Called on the owner; it must stay callable while the source is open.
    void onConnected(std::function<void()> const& listener) final;

    /// @brief How many connections there have been. A listener that finds the count unchanged was called because the
    ///        handshake of the same connection was accepted at last, so nothing that runs on it has ended.
    /// @return The count.
    [[nodiscard]] std::uint64_t connections() const noexcept { return _connects; }

    /// @brief Whether the source's transport is connected now: false from the moment the transport drops until it
    ///        connects again. An in-process source has no transport to lose and stays true.
    /// @return The state.
    [[nodiscard]] bool online() const noexcept { return _online; }

    /// @brief Adds a listener called on the owner each time `online` changes.
    /// @param listener Called with the new state; it must stay callable while the source is open.
    void onOnline(std::function<void(bool online)> listener);

    /// @brief The name of the backend this source's models run on, which `{"env": "backend"}` reads: the
    ///        application's `ui::Backend` names are `primary`, `local` and `remote`.
    /// @return The name; `primary` unless a concrete source says otherwise.
    [[nodiscard]] virtual std::string backendName() const { return "primary"; }

    /// @brief Adds a listener for the events the server sends: what a shell hands to `Session::deliverEvent`.
    /// @param listener Called on the owner, once per event, in the order they arrived.
    void onEvent(std::function<void(wire::EventBody const&)> listener);

    /// @brief What the session's `SessionOptions::watcher` sends the cache's watch changes through: `watcherOver` the
    ///        source's exchange, stamping the session current at each send. Empty for a source whose transport
    ///        carries no server events, such as an in-process one.
    /// @return The watcher, or empty.
    [[nodiscard]] ui::Watcher watcher();

    /// @brief The exchange the UI service is reached by, which a client's other services share.
    /// @return It; empty before the source opened.
    [[nodiscard]] ui::Exchange const& exchange() const noexcept { return _exchange; }

    /// @brief The session every call carries now, which a sign-in replaces.
    /// @return It.
    [[nodiscard]] session::Context const& currentSession() const noexcept { return _session; }

    /// @brief The principal before any sign-in, which `signOut` returns to.
    /// @return It; empty for none.
    [[nodiscard]] virtual std::string signedOutPrincipal() const { return {}; }

protected:
    /// @brief What a concrete source opens with: the bridge's backend and the exchange the UI service is reached by.
    struct Transport {
        /// @brief The backend; owned by the bridge from here on.
        std::unique_ptr<backend::detail::IBackend> backend;
        /// @brief The exchange; it may borrow the backend, which the source guards.
        ui::Exchange exchange;
        /// @brief Whether the server behind the transport sends events and handles `watch`: true for a server, false
        ///        in process.
        bool serverEvents = false;
        /// @brief Where the bridge runs an action sent by id on a local backend; null for the process's.
        std::shared_ptr<model::detail::ActionDispatcher> dispatcher = nullptr;
        /// @brief Where the bridge makes a model bound by id on a local backend; null for the process's.
        std::shared_ptr<model::detail::ModelRegistryFactory> registry = nullptr;
    };

    /// @brief Makes the transport on @p context.
    /// @param context The running frontend's context.
    /// @return The transport, or why there is none.
    [[nodiscard]] virtual std::expected<Transport, ui::ConnectError> connect(ui::AppContext& context) = 0;

    /// @brief How long `open` waits for the bundle before it reports the source unreachable; zero waits forever.
    /// @return The bound.
    [[nodiscard]] virtual std::chrono::milliseconds openTimeout() const { return std::chrono::milliseconds{0}; }

    /// @brief The application release the source's `ui-hello` states, and the server releases it accepts.
    /// @return It; none by default.
    [[nodiscard]] virtual std::optional<release::Agreement> const& release() const;

    /// @brief Releases what `connect` made beside the backend; called by `close`, after the bridge is gone.
    virtual void disconnect() {}

    /// @brief Fetches the `{actionType: schema}` document of one model type, which a `form`, `collection` or
    ///        `wizard` node is built from. The default sends a `schemas` envelope over the source's exchange.
    /// @param modelType The model type id.
    /// @param done      Called once with the document's JSON text, or why there is none.
    virtual void fetchSchemas(std::string const& modelType,
                              std::function<void(std::expected<std::string, std::string>)> done);

    /// @brief The bundle a UI service in this process serves the source from, whose screens keep the documents its
    ///        registry loaded: `documents()` takes one instead of loading its text again when that load would
    ///        repeat (`ui::servedDocument`). The default has none.
    /// @return It; null for a source whose bundle crosses a transport.
    [[nodiscard]] virtual std::shared_ptr<ui::ServedBundle const> inProcessBundle() const { return nullptr; }

    /// @brief The session every request carries, for a source to fill before `open` sends anything.
    /// @return It.
    [[nodiscard]] session::Context& requestSession() noexcept { return _session; }

private:
    // The document @p text of @p screenId loads as against @p catalog: the in-process registry's when that load would
    // repeat, else a load of its own.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the screen, then its text, as `servedDocument` takes them.
    [[nodiscard]] std::expected<std::shared_ptr<ui::Document const>, ui::Refusal> loadScreen(
        std::string_view screenId, std::string_view text, ui::Catalog const& catalog) const;

    // The documents `documents()` loaded, by screen id, each with the text and the catalog load it was loaded for.
    struct LoadedDocument {
        std::string text;
        std::uint64_t catalogLoad = 0;
        std::shared_ptr<ui::Document const> document;
    };
    std::map<std::string, LoadedDocument, std::less<>> _documents;
    // Counts the catalogs loaded, so a document loaded against an older one is loaded again.
    std::uint64_t _catalogLoads = 0;
    // Raised with each session installed: a poll's or a reload's answer of an earlier one is dropped.
    std::uint64_t _generation = 0;
    // A session change whose reload failed: loaded again by the next connect, with the caller told the outcome.
    std::function<void(bool)> _owedReload;
    // The model types whose schemas did not arrive: asked for again by the next connect.
    std::set<std::string, std::less<>> _owedSchemas;
    bool _permittedAsked = false;
    session::Context _session;
    std::shared_ptr<bool> _alive;
    std::unique_ptr<bridge::Bridge> _bridge;
    std::unique_ptr<ui::BridgeDispatcher> _dispatcher;
    // What asks an action's questions, around the dispatcher; and the asker, for the next `open`.
    std::unique_ptr<ui::ConfirmingDispatcher> _confirming;
    model::Asker _ask;
    // The offline queue in front of both: what a screen's calls go through.
    std::unique_ptr<ui::QueueingDispatcher> _queue;
    // Retries the queue while it holds anything: the transports reconnect on their own and tell no one.
    std::optional<reactive::TimerHandle> _replay;
    ui::Exchange _exchange;
    // Whether the open transport's server sends events and handles `watch`.
    bool _serverEvents = false;
    // Called after each connect, and with each event.
    std::vector<std::function<void()>> _connectListeners;
    std::vector<std::function<void(wire::EventBody const&)>> _eventListeners;
    // Whether the transport is connected: set by the backend's connect and disconnect hooks.
    bool _online = true;
    std::vector<std::function<void(bool)>> _onlineListeners;
    // Records a change of connection state on the owner and tells the listeners when it differs.
    void setOnline(bool online);
    // A connect, on the owner: `ui-hello` again once the first bundle loaded, then the listeners.
    void connected();
    // Sends this connection's `ui-hello`. A refusal is reported once a connection and sent again after @p wait, then
    // after longer; the answer of a hello sent again calls the connect listeners, whose watches brought no event while
    // the connection had none negotiated.
    void sayHello(std::chrono::milliseconds wait, bool again);
    // The `ui-hello` this source sends, and the client that opens with it.
    [[nodiscard]] ui::HelloRequest helloRequest() const;
    [[nodiscard]] ui::UiClient uiClient() const;
    // Posts the connect listeners.
    void tellConnected();
    // Counts the connects, so an answer or a wait of an earlier connection does nothing.
    std::uint64_t _connects = 0;
    // The wait before a refused `ui-hello` is sent again.
    reactive::TimerHandle _helloAgain;
    // The connection's `ui-hello` was refused and none has been accepted since.
    bool _helloRefused = false;
    reactive::Scheduler* _scheduler = nullptr;
    // Fetches the schemas of every model type the catalog names, then calls @p done; nothing after `close`.
    void loadSchemas(std::shared_ptr<bool> const& alive, std::function<void()> done);
    // Asks for the schemas of `types`, records what arrives and calls `done` once each is answered.
    void fetchSchemasOf(std::shared_ptr<bool> const& alive, std::vector<std::string> const& types,
                        std::function<void()> done);
    // Reloads for the session installed now; a failure is kept for the next connect.
    void reloadSession(std::function<void(bool)> done);
    // The model types the loaded catalog names: its models, and the model of each action it has facts for.
    [[nodiscard]] std::vector<std::string> modelTypes() const;
    // Asks the server for the texts in `textsLocale()`, keeps the answer in `_texts`, then calls @p done; nothing
    // after `close`.
    void loadTexts(std::shared_ptr<bool> const& alive, std::function<void()> done);
    // Asks for the texts again, and calls `_textsLoaded` once they are answered.
    void reloadTexts();
    // The server's texts for `_textsLocale`, and the locale the last request asked for; empty when that request did
    // not arrive, so it is asked for again.
    ui::MessageCatalogues _texts;
    std::string _textsLocale;
    // What the last `setLocale` asked to be called once its texts are answered, also after a reconnect asks again.
    std::function<void()> _textsLoaded;
    // Records each action's schema of one `{actionType: schema}` document; a document that does not parse adds none.
    void recordSchemas(std::string const& document);
    // The schema of each action, by action id, fetched for every model type the catalog names.
    std::map<std::string, std::string, std::less<>> _schemas;
    // Each model's schemas document as it arrived, or why it did not.
    ui::SchemasByModel _byModel;
    std::optional<ui::LoadedBundle> _loaded;
    // The catalog the screens read through `catalog()`: replaced in place when a sign-in reloads it, so a session
    // built over the first catalog sees the facts of the current one.
    struct CurrentCatalog {
        ui::Catalog facts;
        std::map<std::string, std::string, std::less<>> schemas;
    };
    std::shared_ptr<CurrentCatalog> _current = std::make_shared<CurrentCatalog>();
    // Verified files, kept across reloads: a reload fetches only what the new catalog adds.
    std::shared_ptr<ui::IBundleStore> _store;
    // Fetches the catalog and the bundle for the current session, then the schemas; `done` once they are current.
    void reload(std::shared_ptr<bool> const& alive, std::function<void(std::expected<void, ui::ConnectError>)> done);
    reactive::TimerHandle _timeout;
    // Whether a development poll is in flight.
    bool _polling = false;
};

/// @brief Fetches the screens from a server (`--server`), over the transport the frontend calls for.
class RemoteSource final : public Source {
public:
    /// @brief A source for @p url.
    /// @param url     `ws://host:port`.
    /// @param timeout How long to wait for the bundle before reporting the server unreachable.
    /// @param release The application release this client is, and the server releases it accepts, for a client built
    ///                for one application; none states nothing, as the generic client does. A pair that may not talk
    ///                ends `open` in `ConnectError::Kind::Refused` with the refusal.
    explicit RemoteSource(std::string url, std::chrono::milliseconds timeout = std::chrono::seconds{10},
                          std::optional<release::Agreement> release = std::nullopt);

    /// @brief The backend a remote source runs on.
    /// @return `remote`.
    [[nodiscard]] std::string backendName() const override { return "remote"; }

protected:
    [[nodiscard]] std::expected<Transport, ui::ConnectError> connect(ui::AppContext& context) override;
    [[nodiscard]] std::chrono::milliseconds openTimeout() const override { return _timeout; }

private:
    [[nodiscard]] std::optional<release::Agreement> const& release() const override { return _release; }

    std::string _url;
    std::chrono::milliseconds _timeout;
    std::optional<release::Agreement> _release;
};

/// @brief Runs a linked application in-process (`--app`): its models over a `LocalBackend`, its bundle answered by
///        a `UiService` in the same process, and verified by the same client as a remote one.
class LocalSource final : public Source {
public:
    /// @brief A source for @p app.
    /// @param app   The application.
    /// @param setup Its set-up options.
    LocalSource(LocalApp app, LocalSetup setup);
    ~LocalSource() override;
    LocalSource(LocalSource const&) = delete;
    LocalSource& operator=(LocalSource const&) = delete;
    LocalSource(LocalSource&&) = delete;
    LocalSource& operator=(LocalSource&&) = delete;

    /// @brief The development user, from `--user`.
    /// @return It.
    [[nodiscard]] std::string signedOutPrincipal() const override { return _setup.user; }

    /// @brief The backend a linked application runs on.
    /// @return `local`.
    [[nodiscard]] std::string backendName() const override { return "local"; }

protected:
    [[nodiscard]] std::expected<Transport, ui::ConnectError> connect(ui::AppContext& context) override;
    void disconnect() override;
    void fetchSchemas(std::string const& modelType,
                      std::function<void(std::expected<std::string, std::string>)> done) override;
    [[nodiscard]] std::shared_ptr<ui::ServedBundle const> inProcessBundle() const override { return _served; }

private:
    LocalApp _app;
    LocalSetup _setup;
    bool _setUp = false;
    std::unique_ptr<exec::ThreadPoolExecutor> _workers;
    std::shared_ptr<ui::ServedBundle const> _served;
    std::shared_ptr<ui::UiService> _service;
};

/// @brief The source the client's arguments name: remote for `--server`, local for `--app`.
/// @param args The client's options.
/// @param apps The applications linked in-process.
/// @return The source, or why there is none: an `--app` that names no linked application.
[[nodiscard]] std::expected<std::unique_ptr<Source>, std::string> makeSource(Args const& args,
                                                                             std::vector<LocalApp> const& apps);

}  // namespace morph::client
