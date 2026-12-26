// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <morph/export.hpp>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "../core/bridge.hpp"
#include "../core/executor.hpp"
#include "../reactive/runtime.hpp"
#include "../reactive/signal.hpp"
#include "chat/protocol.hpp"
#include "document.hpp"
#include "expression.hpp"
#include "inspector.hpp"
#include "interpreter.hpp"
#include "route.hpp"
#include "value.hpp"

/// @file
/// @brief The host contract (spec 6 §4): how a host mounts UI documents and closes them, whether it owns its own
///        shell or is the framework's workspace shell, and `DocumentScreenHost`, the framework's host over documents.
///
/// Specified in `docs/spec/ui/host.md`.

namespace morph::ui {

/// @brief A screen's params, by name.
using ParamMap = ValueRecord;

/// @brief Why a screen could not be mounted.
struct MountError {
    /// @brief The screen id asked for.
    std::string screenId;
    /// @brief Why: an unknown screen, a refused param, a refused mount.
    std::string reason;
    /// @brief The JSON Pointer into the document of the refused part when the refusal is about one part, such as
    ///        `/id`; empty otherwise.
    std::string pointer;
};

/// @brief A screen's head beside its title: the eyebrow, the title's runs, the subtitle, the status badges, the tools,
/// the actions and the head's own
///        menu a shell shows above the screen (the document's `eyebrow`, `titleSpans`, `subtitle`, `status`, `tools`,
///        `actions` and `menu`).
///
/// The head is data: the screen evaluates it and the shell draws it, so a host screen's handle can implement it too.
/// The menu and tool members have defaults, for a head that has neither.
class MORPH_API ScreenHead {
public:
    ScreenHead() = default;
    ScreenHead(ScreenHead const&) = delete;
    ScreenHead& operator=(ScreenHead const&) = delete;
    ScreenHead(ScreenHead&&) = delete;
    ScreenHead& operator=(ScreenHead&&) = delete;
    virtual ~ScreenHead() = default;

    /// @brief The title as runs, which a shell that knows them draws in its top bar in place of `title`.
    /// @return It, valid as long as the head; null for a head that has none, as a host screen's by default. It keeps
    ///         its last value once the screen is closed.
    [[nodiscard]] virtual reactive::Computed<std::vector<TextSpan>> const* titleSpans() const { return nullptr; }

    /// @brief Whether the screen's shown root lays itself at the page's edges, so a shell leaves the page uninset
    ///        around it (the document's `pageEdge` on the root, seen through `switch` cases).
    /// @return It, valid as long as the head; null for a head that has none, as a host screen's by default, which a
    ///         shell insets. It keeps its last value once the screen is closed.
    [[nodiscard]] virtual reactive::Computed<bool> const* pageEdge() const { return nullptr; }

    /// @brief Whether the screen's shown root continues the head's block (the document's `headJoined` on the root,
    ///        seen through `switch` cases), so a shell leaves no rule between the head and what follows.
    /// @return It, valid as long as the head; null for a head that has none, as a host screen's by default. It keeps
    ///         its last value once the screen is closed.
    [[nodiscard]] virtual reactive::Computed<bool> const* headJoined() const { return nullptr; }

    /// @brief Where the head's lead (the subtitle and the badges) sits.
    /// @return It, valid as long as the head; null for a head that has none, as a host screen's by default, which is
    ///         `below`. It keeps its last value once the screen is closed.
    [[nodiscard]] virtual reactive::Computed<LeadPlacement> const* leadPlacement() const { return nullptr; }

    /// @brief The text role of the head's title.
    /// @return It, valid as long as the head; null for a head that has none, as a host screen's by default, which is
    ///         `Heading`. It keeps its last value once the screen is closed.
    [[nodiscard]] virtual reactive::Computed<TextRole> const* titleRole() const { return nullptr; }

    /// @brief The name of the surface a shell draws its top bar on while the screen is shown.
    /// @return It, valid as long as the head; null for a head that has none, as a host screen's by default. It keeps
    ///         its last value once the screen is closed. An empty name is none.
    [[nodiscard]] virtual reactive::Computed<std::string> const* headSurface() const { return nullptr; }

    /// @brief The name of the surface a shell draws the page area on while the screen is shown.
    /// @return It, valid as long as the head; null for a head that has none, as a host screen's by default. It keeps
    ///         its last value once the screen is closed. An empty name is the built-in `page` surface.
    [[nodiscard]] virtual reactive::Computed<std::string> const* pageSurface() const { return nullptr; }

    /// @brief The eyebrow, the line a shell draws above the title, as text; empty when the screen declares none.
    /// @return It, valid as long as the head; null for a head that has none, as a host screen's by default. It keeps
    ///         its last value once the screen is closed.
    [[nodiscard]] virtual reactive::Computed<std::string> const* eyebrow() const { return nullptr; }

    /// @brief The eyebrow as runs, which a shell that knows them draws in place of `eyebrow`.
    /// @return It, valid as long as the head; null for a head that has none, as a host screen's by default. It keeps
    ///         its last value once the screen is closed.
    [[nodiscard]] virtual reactive::Computed<std::vector<TextSpan>> const* eyebrowSpans() const { return nullptr; }

    /// @brief The subtitle, as text; empty when the screen declares none.
    /// @return It; it keeps its last value once the screen is closed.
    [[nodiscard]] virtual reactive::Computed<std::string> const& subtitle() const = 0;

    /// @brief The subtitle as runs, which a shell that knows them draws in place of `subtitle`.
    /// @return It, valid as long as the head; null for a head that has none, as a host screen's by default. It keeps
    ///         its last value once the screen is closed.
    [[nodiscard]] virtual reactive::Computed<std::vector<TextSpan>> const* subtitleSpans() const { return nullptr; }

    /// @brief The status badges that are visible, in order.
    /// @return They; empty once the screen is closed.
    [[nodiscard]] virtual reactive::Computed<std::vector<HeadBadge>> const& status() const = 0;

    /// @brief The actions that are visible, in order, each with whether it is enabled.
    /// @return They; empty once the screen is closed.
    [[nodiscard]] virtual reactive::Computed<std::vector<HeadAction>> const& actions() const = 0;

    /// @brief Runs an action's `onClick` as a user event in the screen scope, in one batch.
    /// @param actionId The action's id.
    /// @return Whether it ran: `false`, with a diagnostic, for an id the head does not hold enabled and visible, and
    ///         `false` for a closed screen.
    virtual bool run(std::string_view actionId) = 0;

    /// @brief The head's own menu: its visible entries, in order, each one that is chosen with its id.
    /// @return They, valid as long as the head; null for a head that has no menu, as a host screen's by default.
    [[nodiscard]] virtual reactive::Computed<std::vector<HeadMenuEntry>> const* menu() const { return nullptr; }

    /// @brief The accessible name of the head menu's trigger.
    /// @return It, valid as long as the head; null for a head that has no menu, which a shell labels "More actions".
    [[nodiscard]] virtual reactive::Computed<std::string> const* menuLabel() const { return nullptr; }

    /// @brief Runs a head menu entry's `onClick` as a user event in the screen scope, in one batch.
    /// @param entryId The entry's id.
    /// @return Whether it ran: `false`, with a diagnostic, for an id the menu does not hold enabled and visible, and
    ///         `false` for a closed screen or a head without a menu.
    virtual bool choose(std::string_view entryId);

    /// @brief The head's tools that are visible, in order: search fields and selects, each with its value.
    /// @return They, valid as long as the head; null for a head that has no tools, as a host screen's by default.
    [[nodiscard]] virtual reactive::Computed<std::vector<HeadTool>> const* tools() const { return nullptr; }

    /// @brief Reports a user's edit of a tool: runs a search's `onChange` with `event` the text, or a select's
    ///        `onChoose` with `event` the chosen key, as a user event in the screen scope, in one batch. The tool's
    ///        value changes only when the document's binding does.
    /// @param toolId The tool's id.
    /// @param value  A search's text, or a select's key.
    /// @return Whether it ran: `false`, with a diagnostic, for an id the head does not hold enabled and visible, and
    ///         `false` for a closed screen or a head without tools.
    virtual bool edit(std::string_view toolId, Value const& value);

    /// @brief Reports a user's submit of a search tool: runs its `onSubmit` with `event` its text, as a user event in
    ///        the screen scope, in one batch.
    /// @param toolId The tool's id.
    /// @return Whether it ran: `false`, with a diagnostic, for an id the head does not hold enabled and visible, or
    ///         holds as a select, and `false` for a closed screen or a head without tools.
    virtual bool submit(std::string_view toolId);
};

/// @brief One mounted screen, as its host sees it.
///
/// The host reads `title`, `dirty` and `identity` to show the tab and the unsaved indicator, and closes the screen
/// through `requestClose`. It never destroys a handle whose close is pending, except after `forceClose`.
class MORPH_API ScreenHandle {
public:
    ScreenHandle() = default;
    ScreenHandle(ScreenHandle const&) = delete;
    ScreenHandle& operator=(ScreenHandle const&) = delete;
    ScreenHandle(ScreenHandle&&) = delete;
    ScreenHandle& operator=(ScreenHandle&&) = delete;
    virtual ~ScreenHandle() = default;

    /// @brief The screen's title: the document's `title`, as text.
    /// @return It; it keeps its last value once the screen is closed.
    [[nodiscard]] virtual reactive::Computed<std::string> const& title() const = 0;

    /// @brief Whether the screen has unsaved changes: the document's `dirty`.
    /// @return It; `false` once the screen is closed.
    [[nodiscard]] virtual reactive::Computed<bool> const& dirty() const = 0;

    /// @brief The screen's identity: the document's `identity`, `null` when it declares none. A host re-keys a tab
    ///        when it changes.
    /// @return It; it keeps its last value once the screen is closed.
    [[nodiscard]] virtual reactive::Computed<Value> const& identity() const = 0;

    /// @brief The screen's head beside its title, for a shell to show above it.
    /// @return It, valid as long as the handle: a document screen's (empty values when the document declares no
    ///         head); null for a host screen unless its handle overrides this.
    [[nodiscard]] virtual ScreenHead* head() noexcept { return nullptr; }

    /// @brief Gives the focus again to the control the screen's document marks with `autofocus`: a host that opens
    ///        the screen's container after it mounted the screen calls it once the container is shown. The default
    ///        does nothing.
    virtual void focusAgain() {}

    /// @brief Asks the screen to close (spec 6 §3).
    ///
    /// @p done is called exactly once, posted to the owner, never from inside the document's own handler: with `true`
    /// when the screen closed, `false` when it stays open. A request while one is pending joins it, and is answered
    /// with the same outcome.
    /// @param done Called with the outcome.
    virtual void requestClose(std::function<void(bool closed)> done) = 0;

    /// @brief Closes the screen without asking: skips `onClose` and the close guard, runs `onUnmount`, and answers
    ///        a pending `requestClose` with `true`. For application quit.
    virtual void forceClose() = 0;

    /// @brief Whether the screen has given its result and closes in a moment, so that opening the same screen again
    ///        mounts a new one rather than shows this one.
    /// @return `false` for a handle that does not say.
    [[nodiscard]] virtual bool leaving() const { return false; }

    /// @brief Whether the screen can save its changes: a document screen that declares `onSave`, or a host screen
    ///        whose handle implements `save`. A close guard offers *save and close* only when this is `true`.
    /// @return It; `false` unless a derived handle says otherwise.
    [[nodiscard]] virtual bool canSave() const { return false; }

    /// @brief Saves the screen's changes (spec 6 §15) and answers whether it is then clean.
    ///
    /// A document screen runs `onSave`, waits until nothing pending is left, and answers `true` when `dirty` is then
    /// not `true`. A save while one waits joins it. A screen that cannot save answers `false` at once. @p done is not
    /// called when the screen closes before the save has finished.
    /// @param done Called with whether the screen is clean.
    // NOLINTNEXTLINE(performance-unnecessary-value-param): the base only calls it; overrides keep it.
    virtual void save(std::function<void(bool clean)> done);
};

/// @brief What mounts screens for a host that owns its own shell; the workspace shell is one.
class ScreenHost {
public:
    ScreenHost() = default;
    ScreenHost(ScreenHost const&) = delete;
    ScreenHost& operator=(ScreenHost const&) = delete;
    ScreenHost(ScreenHost&&) = delete;
    ScreenHost& operator=(ScreenHost&&) = delete;
    virtual ~ScreenHost() = default;

    /// @brief Mounts a screen.
    /// @param screenId The screen id.
    /// @param params   Its params.
    /// @return Its handle, or why it could not be mounted.
    [[nodiscard]] virtual std::expected<std::unique_ptr<ScreenHandle>, MountError> mount(std::string_view screenId,
                                                                                         ParamMap params) = 0;

    /// @brief The identity a screen would have with @p params, without mounting it, so a host can focus an open
    ///        screen instead of opening a second.
    /// @param screenId The screen id.
    /// @param params   The params.
    /// @return Its canonical text, or `std::nullopt` for a screen that declares none or whose identity reads more
    ///         than its params.
    [[nodiscard]] virtual std::optional<std::string> identityOf(std::string_view screenId, ParamMap const& params) = 0;

    /// @brief A document asked to open another screen. The host decides whether that is a new tab, a focus or a
    ///        dialog. Implemented by the host.
    /// @param screenId The screen id.
    /// @param params   Its params.
    virtual void onNavigate(std::string_view screenId, ParamMap const& params) = 0;
};

/// @brief Makes a host screen (spec 6 §15): the application's native screen, mounted into a shell's page with
///        @p params. It returns the screen's handle, whose `title`, `dirty`, `identity` and close protocol the shell
///        reads as it does a document screen's, or why it could not be mounted.
using HostScreenFactory = std::function<std::expected<std::unique_ptr<ScreenHandle>, MountError>(
    ParamMap const& params, ContainerWidget& page)>;

/// @brief The host screens an application registers by name: what a catalog entry's `host` names instead of a
///        document.
class MORPH_API ScreenHostRegistry {
public:
    /// @brief Registers a host screen, replacing one of the same name.
    /// @param name    The name a catalog entry's `host` gives.
    /// @param factory What mounts it.
    void add(std::string name, HostScreenFactory factory) {
        _factories.insert_or_assign(std::move(name), std::move(factory));
    }

    /// @brief The factory registered under @p name.
    /// @param name The name.
    /// @return It, or null when none is registered.
    [[nodiscard]] HostScreenFactory const* find(std::string_view name) const;

private:
    std::map<std::string, HostScreenFactory, std::less<>> _factories;
};

/// @brief What the user chose for a dirty screen that is being closed (spec 6 §15).
enum class CloseChoice : std::uint8_t {
    Save,     ///< Run the screen's save, and close it only if it is then clean.
    Discard,  ///< Close it without saving.
    Cancel,   ///< Keep it open.
};

/// @brief What decides a close the document does not decide itself: a dirty screen that declares no `onClose`.
///
/// It asks the user, typically with a dialog, and calls `choose` once. It offers *save and close* only when
/// `screen.canSave()`; `Save` on a screen that cannot save keeps it open. The handle carries the choice out, so
/// `choose` may be called after the handle is gone, and then does nothing.
using CloseGuard = std::function<void(ScreenHandle& screen, std::function<void(CloseChoice choice)> choose)>;

/// @brief How a `DocumentScreenHost` finds documents and mounts them.
struct DocumentScreenHostOptions {
    /// @brief The loaded document of a screen id, or null for an unknown one.
    std::function<std::shared_ptr<Document const>(std::string_view)> documents;
    /// @brief The view backend screens mount on. Borrowed: it outlives every screen.
    IViewBackend* backend = nullptr;
    /// @brief Decides the close of a dirty screen without `onClose`; empty keeps every such screen open.
    CloseGuard guard;
    /// @brief Called when the guard's *save and close* left the screen dirty, before it is kept open, so the host
    ///        shows the failure. Optional.
    std::function<void(ScreenHandle& screen)> saveFailed;
    /// @brief The application's side of the commands the host does not answer itself; `nullptr` answers them "not
    ///        supported". Borrowed.
    InterpreterHost* application = nullptr;
    /// @brief Called with each diagnostic the screens report.
    std::function<void(Refusal const&)> diagnostics;
};

namespace detail::host {

/// @brief The text a title value shows.
/// @param value The title's value.
/// @return A string as is, `null` as empty, anything else as its canonical JSON.
[[nodiscard]] MORPH_API std::string titleText(Value const& value);

}  // namespace detail::host

/// @brief The canonical text of a screen's identity: what `DocumentScreenHost::identityOf` answers, so
///        `identityOf(id, params) == identityKey(handle.identity().peek())` says whether a mounted screen is the one
///        those params would open.
/// @param identity The identity value.
/// @return Its JSON with record fields in name order, or `std::nullopt` for `null` (a screen without an identity).
[[nodiscard]] MORPH_API std::optional<std::string> identityKey(Value const& identity);

/// @brief Whether two identities name the same screen instance: their keys are equal, and neither is `null`.
/// @param lhs One identity.
/// @param rhs The other.
/// @return True when both have a key and the keys are equal; `null` equals nothing, itself included.
[[nodiscard]] MORPH_API bool sameIdentity(Value const& lhs, Value const& rhs);

/// @brief The framework's `ScreenHost` over UI documents: it mounts them through an `Interpreter`, closes them by the
///        protocol of spec 6 §3, and hands a document's `navigate` to `onNavigate`, which the deriving host
///        implements.
///
/// It is the interpreter's `InterpreterHost` for `navigate`; every other command goes to the application's host, if
/// one was given. Everything runs on the runtime's owner.
class MORPH_API DocumentScreenHost : public ScreenHost, private InterpreterHost {
public:
    /// @brief A host over @p session and @p dispatcher.
    /// @param session    The session the screens share. Borrowed: it outlives the host.
    /// @param dispatcher Where model calls go. Borrowed: it outlives the host.
    /// @param options    The documents, the backend, the close guard and the application's host.
    /// @throws std::invalid_argument without a document lookup or a backend.
    DocumentScreenHost(Session& session MORPH_LIFETIMEBOUND, Dispatcher& dispatcher MORPH_LIFETIMEBOUND,
                       DocumentScreenHostOptions options);

    /// @brief Mounts a document screen.
    /// @param screenId The screen id.
    /// @param params   Its params.
    /// @return Its handle, or why it could not be mounted: an unknown screen, or the interpreter's refusal.
    [[nodiscard]] std::expected<std::unique_ptr<ScreenHandle>, MountError> mount(std::string_view screenId,
                                                                                 ParamMap params) override {
        return mountAt(screenId, params, nullptr);
    }

    /// @brief Mounts a screen as `mount` does, with its root widget appended to @p parent instead of made a backend
    ///        root: how a shell puts a screen in its own container, such as a tab's page.
    /// @param screenId The screen id.
    /// @param params   Its params.
    /// @param parent   The container; it outlives the handle.
    /// @return Its handle, or why it could not be mounted.
    [[nodiscard]] std::expected<std::unique_ptr<ScreenHandle>, MountError> mountInto(
        std::string_view screenId, ParamMap const& params, ContainerWidget& parent MORPH_LIFETIMEBOUND) {
        return mountAt(screenId, params, &parent);
    }

    /// @brief Mounts the app document as the session's root scope (spec 6 §5) through this host's own interpreter, so
    ///        its commands reach the same hosts as the screens' commands do (its `navigate` is this host's) and its
    ///        diagnostics reach the same `diagnostics` callback.
    ///
    /// Destroy the root after the screens that read `app.*` and before this host: destroying it runs its `onUnmount`
    /// through this host.
    /// @param document The app document, loaded.
    /// @return The root, or why it was refused: no document, a document whose id is not `app`, or a second root on
    ///         the session.
    [[nodiscard]] std::expected<std::unique_ptr<AppRoot>, MountError> mountApp(
        std::shared_ptr<Document const> document);

    /// @brief The identity a document screen would have with @p params: its `identity` evaluated over the params,
    ///        a declared optional param they lack read as `null`, as a mount binds it.
    /// @param screenId The screen id.
    /// @param params   The params.
    /// @return Its canonical text, or `std::nullopt` for an unknown screen, one without `identity`, or one whose
    ///         identity reads more than its params or is `null`.
    [[nodiscard]] std::optional<std::string> identityOf(std::string_view screenId, ParamMap const& params) override;

    /// @brief Starts the requests of a screen's `prefetch` queries before it mounts (spec 5 §5), so the screen mounts
    ///        on a warm cache: what a shell does when the pointer rests on an entry for a screen that is not open.
    ///
    /// Each named query's body is evaluated over @p params alone and its entry warmed through the session's cache,
    /// under the token the mounted screen's alias will have. A keyed alias's token follows from its key, and a
    /// stateless model's is shared. A private alias gets a fresh token when the screen mounts, so nothing could read
    /// what a prefetch warmed: its queries are skipped, as are evaluations, a key or body that reads more than the
    /// params, and an entry that is already fresh or in flight.
    /// @param screenId The screen id; an unknown one does nothing.
    /// @param params   The params it would mount with.
    void prefetch(std::string_view screenId, ParamMap const& params);

    /// @brief The route of a screen instance (spec 6 §20): `routeOf` over the screen's declared params.
    /// @param screenId The screen id.
    /// @param params   Its params.
    /// @return The route, or why it has none: an unknown screen, or a param with no route form.
    [[nodiscard]] std::expected<std::string, std::string> routeOf(std::string_view screenId,
                                                                  ParamMap const& params) const;

    /// @brief Reads a route back against the screen it names (`parseRoute` over this host's documents).
    /// @param route The route.
    /// @return The screen and its params, or why the route is refused.
    [[nodiscard]] std::expected<Route, std::string> parseRoute(std::string_view route) const {
        return ::morph::ui::parseRoute(route, _options.documents);
    }

    /// @brief A document asked to open another screen, with how (`as`). The default hands the screen and its params
    ///        to `onNavigate(screenId, params)`; a host that shows dialogs, drawers or windows overrides this one.
    /// @param request The request: screen, params, `as`.
    virtual void onNavigate(NavigateRequest const& request);

    using ScreenHost::onNavigate;

    /// @brief A screen this host mounted closed itself, by `return` or `close: self` (spec 6 §16). Called after the
    ///        screen is closed, posted to the owner; the host drops its tab or dialog. The default does nothing.
    /// @param screen The handle, closed.
    virtual void onScreenClosed(ScreenHandle& screen) { static_cast<void>(screen); }

    /// @brief Mounts a screen this host mounted again, on another document of the same screen: a development reload
    ///        (spec 5 §12) or a draft (`mountDraft`, `discardDraft`).
    ///
    /// The new screen is mounted with the same params in the same place, and each state of its own scope starts from
    /// the old screen's value of the state of the same name and type; any other state starts from its init. The old
    /// screen is then destroyed, which runs its `onUnmount`, and the handle shows the new one: its `title`, `dirty`
    /// and `identity` follow it, and a pending call stays tied to it. A refused mount keeps the old screen.
    /// @param handle   A handle this host mounted.
    /// @param document The other document of the same screen, loaded.
    /// @return Nothing, or why the old screen was kept: a foreign or closed handle, a close or save in progress, or
    ///         the interpreter's refusal of the new document.
    [[nodiscard]] std::expected<void, MountError> remount(ScreenHandle& handle,
                                                          std::shared_ptr<Document const> document);

    /// @brief Mounts @p draft in place of a screen this host mounted, as `remount` does, and marks the handle as
    ///        showing a draft.
    ///
    /// A draft keeps the screen's id, so the handle's identity, its route and a shell's record of the tab name the
    /// screen, never the draft. While a draft is mounted the handle is `dirty`, so a close asks the close guard first.
    /// A second draft replaces the first.
    /// @param handle A handle this host mounted.
    /// @param draft  The draft, loaded; its `id` is the screen's.
    /// @return Nothing, or why the screen was kept as it was: a draft whose id is not the screen's, or what `remount`
    ///         refuses.
    [[nodiscard]] std::expected<void, MountError> mountDraft(ScreenHandle& handle,
                                                             std::shared_ptr<Document const> draft);

    /// @brief Mounts the screen's own document in place of its draft, as `remount` does: the document `documents`
    ///        answers for the screen's id now, so a development reload since the draft began is seen.
    /// @param handle A handle this host mounted, showing a draft.
    /// @return Nothing, or why the draft was kept: no draft is mounted, `documents` answers nothing for the screen's
    ///         id, or what `remount` refuses.
    [[nodiscard]] std::expected<void, MountError> discardDraft(ScreenHandle& handle);

    /// @brief Ends a draft without remounting: what is mounted stays, and the handle no longer shows a draft. What a
    ///        shell does once the draft was saved.
    /// @param handle A handle this host mounted; a foreign one, or one with no draft, is left as it is.
    static void endDraft(ScreenHandle& handle);

    /// @brief Marks what a handle shows as a draft again, without remounting: the undo of `endDraft` for a shell
    ///        whose replacement of the tab did not happen.
    /// @param handle A handle this host mounted; a foreign or closed one is left as it is.
    static void resumeDraft(ScreenHandle& handle);

    /// @brief Whether a handle this host mounted shows a draft. A tracked read.
    /// @param handle A handle.
    /// @return Whether it does; `false` for a foreign or closed handle.
    [[nodiscard]] static bool drafted(ScreenHandle const& handle);

    /// @brief Whether a handle this host mounted shows a draft, read without tracking: for code that is not a
    ///        reactive computation.
    /// @param handle A handle.
    /// @return Whether it does; `false` for a foreign or closed handle.
    [[nodiscard]] static bool draftedNow(ScreenHandle const& handle);

    /// @brief The id of the screen a handle this host mounted shows, a draft's included (a draft keeps the screen's).
    /// @param handle A handle.
    /// @return The id; nothing for a foreign or closed handle.
    [[nodiscard]] static std::optional<std::string> screenIdOf(ScreenHandle const& handle);

    /// @brief The params a handle this host mounted was mounted with.
    /// @param handle A handle.
    /// @return The params; nothing for a foreign handle.
    [[nodiscard]] static std::optional<ParamMap> paramsOf(ScreenHandle const& handle);

    /// @brief What a chat turn says about a screen this host mounted: its id and title, its params and identity, and
    ///        the aliases of its own scope that hold an instance. `TurnRequest::text` is left for the caller.
    /// @param handle A handle this host mounted.
    /// @return The context; nothing for a closed or foreign handle.
    [[nodiscard]] static std::optional<chat::TurnRequest> chatContext(ScreenHandle& handle);

    /// @brief The development inspector over a screen this host mounted (spec 6 §21): what a shell's inspector window
    ///        reads. It hands out no access to the screen beyond the inspector's own read-only view and its
    ///        `refetch` command.
    /// @param handle A handle this host mounted.
    /// @return The inspector, valid until the screen closes or is remounted; nothing for a closed or foreign handle,
    ///         and nothing for a screen whose session has `DevelopmentTools::Off`.
    [[nodiscard]] static std::optional<Inspector> inspector(ScreenHandle& handle);

    /// @brief Cancels every call no mount has adopted: each one's `onCancel` runs, oldest first. What a shell does
    ///        when it closes every screen, so no call outlives the screens it was filed among and a later mount never
    ///        answers an opener that is gone.
    void cancelUnclaimedCalls();

    /// @brief The root widget of a handle this host mounted, which a host places in its own layout.
    /// @param handle A handle this host mounted.
    /// @return Its root widget, or `nullptr` for a closed or foreign handle.
    [[nodiscard]] static Widget* rootOf(ScreenHandle const& handle);

protected:
    /// @brief Answers with a cancel the call of a navigation this host handled without mounting a document screen:
    ///        the oldest unclaimed call of that screen and params, the one a mount would have adopted. Its `onCancel`
    ///        runs, and the cancel is reported to `diagnostics`.
    ///
    /// A host calls it once for each navigation whose `NavigateRequest::call` is set and that mounted no document
    /// screen: one that focused an open tab, a refused mount, a host screen (which adopts no call) and a navigation
    /// it dropped. A call left unclaimed would otherwise never be answered, and the next mount of that screen with
    /// those params, opened for any reason, would answer an opener that never opened it.
    /// @param screenId The screen the navigation named.
    /// @param params   Its params.
    void settleCall(std::string_view screenId, ParamMap const& params);

private:
    // How a prefetch reaches the instance the mounted screen's alias will bind.
    struct Binding {
        std::string token;
        bridge::BindSharing sharing = bridge::BindSharing::Private;
        std::string instanceKey;
    };

    // The binding of @p model over @p params, or nothing for an instance the mounted screen will not share.
    [[nodiscard]] std::optional<Binding> bindingOf(ModelDecl const& model, ParamMap const& params) const;

    // The mount itself, under @p parent or as a backend root.
    std::expected<std::unique_ptr<ScreenHandle>, MountError> mountAt(std::string_view screenId, ParamMap const& params,
                                                                     ContainerWidget* parent);

    // The interpreter's refusal of a mount, as the host reports it.
    [[nodiscard]] static MountError mountErrorOf(std::string_view screenId, Refusal const& refusal);

    /// A screen opened to answer its opener (spec 6 §16): answered exactly once, by `return`, by `close: self`, or by
    /// the screen closing any other way, which is a cancel.
    struct MORPH_API Call {
        std::string screen;
        ParamMap params;
        std::function<void(Value)> onResult;
        std::function<void()> onCancel;
        bool answered = false;

        void answer(std::optional<Value> result);
    };

    /// The handle of a document screen. Its state is shared with the posts it makes, so a post that runs after the
    /// handle is gone finds the screen already closed.
    // Both bases carry default bodies a host screen relies on, so neither is a pure interface; the handle is the
    // screen as its host sees it and as its shell draws it at once.
    // NOLINTNEXTLINE(misc-multiple-inheritance)
    class MORPH_API Handle final : public ScreenHandle, public ScreenHead {
    public:
        Handle(std::unique_ptr<Screen> screen, CloseGuard guard, std::function<void(ScreenHandle&)> saveFailed)
            : _state{std::make_shared<State>(std::move(screen), std::move(guard), std::move(saveFailed))} {
            _state->self = this;
        }

        ~Handle() override;

        Handle(Handle const&) = delete;
        Handle& operator=(Handle const&) = delete;
        Handle(Handle&&) = delete;
        Handle& operator=(Handle&&) = delete;

        [[nodiscard]] reactive::Computed<std::string> const& title() const override { return _state->title; }
        [[nodiscard]] reactive::Computed<bool> const& dirty() const override { return _state->dirty; }
        [[nodiscard]] reactive::Computed<Value> const& identity() const override { return _state->identity; }

        [[nodiscard]] ScreenHead* head() noexcept override { return this; }
        [[nodiscard]] reactive::Computed<std::vector<TextSpan>> const* titleSpans() const override {
            return &_state->titleSpans;
        }
        [[nodiscard]] reactive::Computed<bool> const* pageEdge() const override { return &_state->pageEdge; }
        [[nodiscard]] reactive::Computed<bool> const* headJoined() const override { return &_state->headJoined; }
        [[nodiscard]] reactive::Computed<LeadPlacement> const* leadPlacement() const override {
            return &_state->leadPlacement;
        }
        [[nodiscard]] reactive::Computed<TextRole> const* titleRole() const override { return &_state->titleRole; }
        [[nodiscard]] reactive::Computed<std::string> const* headSurface() const override {
            return &_state->headSurface;
        }
        [[nodiscard]] reactive::Computed<std::string> const* pageSurface() const override {
            return &_state->pageSurface;
        }
        [[nodiscard]] reactive::Computed<std::string> const* eyebrow() const override { return &_state->eyebrow; }
        [[nodiscard]] reactive::Computed<std::vector<TextSpan>> const* eyebrowSpans() const override {
            return &_state->eyebrowSpans;
        }
        [[nodiscard]] reactive::Computed<std::string> const& subtitle() const override { return _state->subtitle; }
        [[nodiscard]] reactive::Computed<std::vector<TextSpan>> const* subtitleSpans() const override {
            return &_state->subtitleSpans;
        }
        [[nodiscard]] reactive::Computed<std::vector<HeadBadge>> const& status() const override {
            return _state->status;
        }
        [[nodiscard]] reactive::Computed<std::vector<HeadAction>> const& actions() const override {
            return _state->actions;
        }
        bool run(std::string_view actionId) override {
            return _state->screen != nullptr && _state->screen->runAction(actionId);
        }
        [[nodiscard]] reactive::Computed<std::vector<HeadMenuEntry>> const* menu() const override {
            return &_state->menu;
        }
        [[nodiscard]] reactive::Computed<std::string> const* menuLabel() const override { return &_state->menuLabel; }
        bool choose(std::string_view entryId) override {
            return _state->screen != nullptr && _state->screen->chooseMenuEntry(entryId);
        }
        [[nodiscard]] reactive::Computed<std::vector<HeadTool>> const* tools() const override {
            return &_state->tools;
        }
        bool edit(std::string_view toolId, Value const& value) override {
            return _state->screen != nullptr && _state->screen->editTool(toolId, value);
        }
        bool submit(std::string_view toolId) override {
            return _state->screen != nullptr && _state->screen->submitTool(toolId);
        }

        void focusAgain() override {
            if (_state->screen != nullptr) {
                _state->screen->focusAgain();
            }
        }

        void requestClose(std::function<void(bool closed)> done) override { State::request(_state, std::move(done)); }

        void forceClose() override { _state->finish(true); }

        [[nodiscard]] bool canSave() const override { return _state->canSave(); }

        void save(std::function<void(bool clean)> done) override { State::save(_state, std::move(done)); }

        [[nodiscard]] Widget* root() const { return _state->screen ? &_state->screen->root() : nullptr; }

        /// What a remount does to the draft mark; `Begin` and `End` change it in the batch that swaps the screen, so
        /// no frame shows the new screen with the old mark.
        enum class DraftChange : std::uint8_t { Keep, Begin, End };

        /// Whether a draft is mounted; a tracked read.
        [[nodiscard]] bool drafted() const { return _state->drafted.get(); }

        /// Whether a draft is mounted; an untracked read.
        [[nodiscard]] bool draftedNow() const { return _state->drafted.peek(); }

        /// Ends the draft without remounting.
        void endDraft() {
            _state->runtime->batch([this] { _state->drafted.set(false); });
        }

        /// Marks the mounted document as a draft again, without remounting.
        void resumeDraft() {
            _state->runtime->batch([this] { _state->drafted.set(true); });
        }

        /// The screen while it is open; null once it closed.
        [[nodiscard]] Screen* screen() const { return _state->screen.get(); }

        /// What the screen was mounted with.
        [[nodiscard]] ParamMap const& params() const { return _state->params; }

        /// Records what the screen was mounted with, so a remount mounts the same instance in the same place.
        void placed(ParamMap params, ContainerWidget* parent);

        /// Mounts @p document with the screen's params, keeping its state by name and type, and replaces the
        /// screen with it; on a refusal the screen stays as it was.
        std::expected<void, MountError> remount(Interpreter& interpreter, std::shared_ptr<Document const> document,
                                                IViewBackend& backend, DraftChange draft = DraftChange::Keep);

        /// The call this screen answers, if it was opened as one.
        void answers(std::shared_ptr<Call> call) { _state->call = std::move(call); }

        /// Closes the screen after its own `return` or `close: self` has answered: posted, since the command that
        /// asked for it is still running in the screen.
        void closeItself(std::function<void(ScreenHandle&)> closed);

        /// `closeItself` as a call that needs no handle: it closes the screen if that is still open.
        [[nodiscard]] std::function<void()> closer(std::function<void(ScreenHandle&)> closed) const;

        /// Runs @p proceed: at once, or when an unsaved draft is mounted, once the guard answered to discard it. Any
        /// other answer is what it is to a close.
        void confirmDraft(std::function<void()> proceed) const;

        /// The screen has answered its call and is about to close: no navigation is answered by showing it.
        void leave() const { _state->leaving = true; }

        [[nodiscard]] bool leaving() const override { return _state->leaving; }

        /// Whether @p instance is the screen this handle shows now.
        [[nodiscard]] bool shows(void const* instance) const noexcept {
            return _state->screen != nullptr && _state->screen->instance() == instance;
        }

        /// Whether this screen answers @p call and is still open.
        [[nodiscard]] bool answering(std::shared_ptr<Call> const& call) const {
            return _state->screen && _state->call == call;
        }

    private:
        struct MORPH_API State {
            /// Whether the screen is mounted and its reads are current.
            [[nodiscard]] bool live() const { return !closed.get() && generation.get() >= 0; }

            /// A read that follows @p read on the open screen and, once the screen is gone, answers the value it read
            /// last, kept in @p last.
            template <typename Last, typename Read>
            [[nodiscard]] auto remembered(Last& last, Read read) {
                return [this, &last, read] {
                    if (live()) {
                        last = read(*screen);
                    }
                    return last;
                };
            }

            /// A read that follows @p read on the open screen and, once the screen is gone, answers an empty value.
            template <typename Read>
            [[nodiscard]] auto emptyOnceClosed(Read read) {
                return [this, read] {
                    using Result = std::invoke_result_t<Read, Screen&>;
                    return live() ? read(*screen) : Result{};
                };
            }

            State(std::unique_ptr<Screen> mounted, CloseGuard closeGuard,
                  std::function<void(ScreenHandle&)> onSaveFailed)
                : screen{std::move(mounted)},
                  runtime{&screen->runtime()},
                  guard{std::move(closeGuard)},
                  saveFailed{std::move(onSaveFailed)},
                  closed{*runtime, false},
                  generation{*runtime, 0},
                  drafted{*runtime, false},
                  title{*runtime,
                        remembered(lastTitle, [](Screen& open) { return detail::host::titleText(open.title()); })},
                  dirty{*runtime, [this] { return live() && (drafted.get() || screen->dirty()); }},
                  identity{*runtime,
                           [this] {
                               if (live() && drafted.get()) {
                                   return draftIdentity;
                               }
                               return remembered(lastIdentity, [](Screen& open) { return open.identity(); })();
                           }},
                  titleSpans{*runtime, remembered(lastTitleSpans, [](Screen& open) { return open.titleSpans(); })},
                  pageEdge{*runtime, remembered(lastPageEdge, [](Screen& open) { return open.pageEdge(); })},
                  headJoined{*runtime, remembered(lastHeadJoined, [](Screen& open) { return open.headJoined(); })},
                  leadPlacement{*runtime,
                                remembered(lastLeadPlacement, [](Screen& open) { return open.leadPlacement(); })},
                  titleRole{*runtime, remembered(lastTitleRole, [](Screen& open) { return open.titleRole(); })},
                  headSurface{*runtime, remembered(lastHeadSurface, [](Screen& open) { return open.headSurface(); })},
                  pageSurface{*runtime, remembered(lastPageSurface, [](Screen& open) { return open.pageSurface(); })},
                  eyebrow{*runtime, remembered(lastEyebrow,
                                               [](Screen& open) { return detail::host::titleText(open.eyebrow()); })},
                  eyebrowSpans{*runtime,
                               remembered(lastEyebrowSpans, [](Screen& open) { return open.eyebrowSpans(); })},
                  subtitle{
                      *runtime,
                      remembered(lastSubtitle, [](Screen& open) { return detail::host::titleText(open.subtitle()); })},
                  subtitleSpans{*runtime,
                                remembered(lastSubtitleSpans, [](Screen& open) { return open.subtitleSpans(); })},
                  status{*runtime, emptyOnceClosed([](Screen& open) { return open.status(); })},
                  actions{*runtime, emptyOnceClosed([](Screen& open) { return open.actions(); })},
                  menu{*runtime, emptyOnceClosed([](Screen& open) { return open.menu(); })},
                  menuLabel{*runtime, remembered(lastMenuLabel, [](Screen& open) { return open.menuLabel(); })},
                  tools{*runtime, emptyOnceClosed([](Screen& open) { return open.tools(); })} {}

            State(State const&) = delete;
            State& operator=(State const&) = delete;
            State(State&&) = delete;
            State& operator=(State&&) = delete;
            ~State() = default;

            /// Starts a close, or joins the one in progress.
            static void request(std::shared_ptr<State> const& state, std::function<void(bool)> done);

            /// A wait for the screen to have nothing pending; the id tells a posted task whether it is still current.
            struct Watch {
                /// @brief The effect that watches `pending()`; null when nothing is watched.
                std::unique_ptr<reactive::Effect> effect;
                /// @brief Which watch this is, among every watch the screen made.
                std::uint64_t id = 0;
            };

            /// Runs @p then once the screen has nothing pending, in a task posted to the owner, so the commands that
            /// settled the work (a mutation's `onSuccess`) have run. @p slot holds the watch; resetting it, or closing
            /// the screen, cancels it.
            static void whenSettled(std::shared_ptr<State> const& state, Watch State::* slot,
                                    std::function<void(State&)> then);

            /// Runs `onClose` and decides the close; @p guarded is whether the close guard was already asked, so a
            /// dirty screen without `onClose` closes rather than asks again.
            static void proceed(std::shared_ptr<State> const& state, bool guarded);

            /// Whether the screen has answered its call, which closes it in a later task.
            bool leaving = false;

            /// Asks the close guard; one that throws leaves the screen open.
            static void askGuard(std::shared_ptr<State> const& state, std::function<void(CloseChoice)> const& answer);

            /// Whether the screen is open and declares `onSave`.
            [[nodiscard]] bool canSave() const { return screen && screen->declares("onSave"); }

            /// Runs `onSave`, or joins the save in progress, and answers once nothing is pending.
            static void save(std::shared_ptr<State> const& state, std::function<void(bool)> done);

            /// Carries out the guard's choice for the close in progress.
            static void choose(std::shared_ptr<State> const& state, CloseChoice choice);

            /// Ends the close in progress: closes the screen or keeps it open, and answers every request.
            void decide(bool close);

            /// Closes the screen now, answering every pending request with `true`.
            void finish(bool answer);

            /// Posts each answer to the owner, so none runs inside the document's own handler.
            void post(std::vector<std::function<void(bool)>> answers, bool answer) const;

            std::unique_ptr<Screen> screen;
            reactive::Runtime* runtime;
            CloseGuard guard;
            Handle* self = nullptr;
            std::shared_ptr<Call> call;
            bool closing = false;
            std::vector<std::function<void(bool)>> waiting;
            std::function<void(ScreenHandle&)> saveFailed;
            Watch settled;
            std::vector<std::function<void(bool)>> saving;
            Watch saved;
            std::uint64_t watches = 0;
            std::string lastTitle;
            Value lastIdentity;
            // The identity the screen had when its draft began; the handle answers it while a draft is mounted, so a
            // draft never changes which screen the handle names.
            Value draftIdentity;
            std::vector<TextSpan> lastTitleSpans;
            bool lastPageEdge = false;
            bool lastHeadJoined = false;
            LeadPlacement lastLeadPlacement = LeadPlacement::Below;
            TextRole lastTitleRole = TextRole::Heading;
            std::string lastHeadSurface;
            std::string lastPageSurface;
            std::string lastEyebrow;
            std::vector<TextSpan> lastEyebrowSpans;
            std::string lastSubtitle;
            std::vector<TextSpan> lastSubtitleSpans;
            std::string lastMenuLabel = "More actions";
            // What the screen was mounted with, for a remount.
            ParamMap params;
            ContainerWidget* parent = nullptr;
            reactive::Signal<bool> closed;
            // Bumped when a remount replaces the screen, so the values below read the new one.
            reactive::Signal<int> generation;
            // Whether a draft is mounted in place of the screen's own document; the handle is dirty while it is.
            reactive::Signal<bool> drafted;
            reactive::Computed<std::string> title;
            reactive::Computed<bool> dirty;
            reactive::Computed<Value> identity;
            reactive::Computed<std::vector<TextSpan>> titleSpans;
            reactive::Computed<bool> pageEdge;
            reactive::Computed<bool> headJoined;
            reactive::Computed<LeadPlacement> leadPlacement;
            reactive::Computed<TextRole> titleRole;
            reactive::Computed<std::string> headSurface;
            reactive::Computed<std::string> pageSurface;
            reactive::Computed<std::string> eyebrow;
            reactive::Computed<std::vector<TextSpan>> eyebrowSpans;
            reactive::Computed<std::string> subtitle;
            reactive::Computed<std::vector<TextSpan>> subtitleSpans;
            reactive::Computed<std::vector<HeadBadge>> status;
            reactive::Computed<std::vector<HeadAction>> actions;
            reactive::Computed<std::vector<HeadMenuEntry>> menu;
            reactive::Computed<std::string> menuLabel;
            reactive::Computed<std::vector<HeadTool>> tools;
        };

        std::shared_ptr<State> _state;
    };

    // InterpreterHost: navigation is the host's; everything else is the application's.

    bool navigate(NavigateRequest const& request, std::function<void(Value)> onResult,
                  std::function<void()> onCancel) override;

    bool closeSelf(std::string const& screen, std::optional<Value> result) override;
    bool closeInstance(void const* instance, std::string const& screen, std::optional<Value> result) override;

    /// Ties a mounted screen to the call that opened it: the oldest unclaimed call of that screen and params.
    void adoptCall(Handle& handle, std::string_view screenId, ParamMap const& params);
    bool hostCommand(std::string const& name, Value const& args) override {
        return _options.application != nullptr && _options.application->hostCommand(name, args);
    }
    bool switchBackend(std::string const& name, std::function<void(std::expected<void, std::string>)> done) override {
        return _options.application != nullptr && _options.application->switchBackend(name, std::move(done));
    }
    void resetPrefs(std::string const& screen, std::string const& point) override;
    void setLocale(std::string const& locale) override;
    bool notify(std::string const& text, std::string const& role) override {
        return _options.application != nullptr && _options.application->notify(text, role);
    }
    bool signIn(Value const& reply) override {
        return _options.application != nullptr && _options.application->signIn(reply);
    }
    void signOut() override;
    bool setAppValue(std::string const& name, Value const& value) override {
        return _options.application != nullptr && _options.application->setAppValue(name, value);
    }
    bool uploadFor(UploadRequest const& request, std::function<void(Value)> progress,
                   std::function<void(std::expected<Value, std::string>)> done) override;
    bool download(Value const& file, std::string const& option, Value const& name,
                  std::function<void(std::expected<Value, std::string>)> done) override {
        return _options.application != nullptr && _options.application->download(file, option, name, std::move(done));
    }
    bool readFile(Value const& file, std::size_t maxBytes,
                  std::function<void(std::expected<InlineFile, std::string>)> done) override {
        return _options.application != nullptr && _options.application->readFile(file, maxBytes, std::move(done));
    }
    bool saveFile(InlineFile const& file, std::string const& option,
                  std::function<void(std::expected<Value, std::string>)> done) override {
        return _options.application != nullptr && _options.application->saveFile(file, option, std::move(done));
    }
    void preferenceChanged(std::string const& screen, std::string const& point, Value const& value) override;
    void permissionsStale() override;

    /// A call a mounted screen answers, newest last.
    struct OpenCall {
        std::weak_ptr<Call> call;
        Handle* handle = nullptr;
    };

    /// Keeps what a screen returns while it is being mounted for a call it has not adopted yet.
    [[nodiscard]] bool returnedWhileMounting(std::string const& screen, std::optional<Value>& result);

    /// `answerCall`, once the person agreed to discard the draft the screen shows, if it shows one.
    void answerConfirmed(std::shared_ptr<Call> const& call, Handle const& handle, std::optional<Value> result);

    /// Answers @p call with @p result and closes the screen that answered, whose handle is @p handle.
    void answerCall(std::shared_ptr<Call> const& call, Handle const& handle, std::optional<Value> result);

    DocumentScreenHostOptions _options;
    Session* _session;
    Dispatcher* _dispatcher;
    std::vector<std::shared_ptr<Call>> _unclaimed;
    // A screen being mounted for a call it has not adopted yet, and what its `onMount` returned.
    struct Mounting {
        std::string screen;
        bool returned = false;
        std::optional<Value> result;
    };
    std::vector<Mounting*> _mounting;
    std::vector<OpenCall> _open;
    Interpreter _interpreter;
};

}  // namespace morph::ui
