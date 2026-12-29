// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <morph/core/boxed.hpp>
#include <morph/export.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace morph::session {

/// @brief Answers to the questions of an action, by question id.
using Answers = std::map<std::string, std::string, std::less<>>;

/// @brief Per-call session context carried through the bridge to the model.
///
/// `Context` is an open data bag: callers populate whichever fields make sense
/// for the app (user identity, request tracing, locale, app-specific metadata).
/// The framework only inspects `principal` and the action ids when consulting
/// the configured `IAuthorizer`; everything else is passed through verbatim
/// from caller to model.
///
/// On remote backends the `Context` is serialised into the wire envelope, so
/// the server-side `RemoteServer` sees the same values the GUI sent. On the
/// local backend it travels in-memory via the `ActionCall`.
struct Context {
    /// @brief Auth principal (user id).
    ///
    /// On the client this is whatever the caller sets and is **not** trustworthy
    /// on its own — it is untrusted wire input. When a verifying authorizer (e.g.
    /// `SigningAuthorizer`, `session_auth.hpp`) is installed, `RemoteServer`
    /// **overwrites** this field with the principal extracted from a valid
    /// `token` before dispatch, so `session::current()->principal` read inside a
    /// model is the authenticated identity, not the client's claim.
    std::string principal;

    /// @brief Bearer credential verified server-side (empty if unauthenticated).
    ///
    /// Typically a signed token minted by a login action via
    /// `session::TokenIssuer` and attached to every call (see `session_auth.hpp`
    /// and `docs/spec/security.md`). Travels in the wire envelope's `session`.
    std::string token;

    /// @brief Stable id used for distributed tracing / log correlation. Empty if unused.
    std::string requestId;

    /// @brief BCP-47 locale tag (e.g. `en-US`, `fr-FR`) for i18n. Empty for app default.
    std::string locale;

    /// @brief Free-form bag of string→string metadata (feature flags, A/B buckets, …).
    std::unordered_map<std::string, std::string> metadata;

    /// @brief The answers this call gives to the questions its earlier attempts asked; absent for a call that
    ///        answers none. Set on one call, never on a default session. See `docs/spec/core/confirmations.md`.
    ///
    /// The client's word, like the payload: `model::askUser` holds each to what the action allows.
    Boxed<Answers> answers;
};

/// @brief What started an execute, as the server says.
///
/// Deliberately not part of `Context`: a `Context` arrives in the envelope, so a client can send anything in it. A
/// `RunOrigin` is passed by server-side code through `RemoteServer::executeWithOrigin`, has no wire form, and is read
/// through `currentOrigin()`.
struct RunOrigin {
    /// @brief What started the run, such as `assistant`.
    std::string kind;
    /// @brief The words that led to it.
    std::string text;
};

/// @brief The signed-in user's verified identity, readable outside a dispatch.
///
/// `Context::principal` only exists *during* a dispatch — `session::current()`
/// returns `nullptr` outside one, so UI code (a button's enabled state, a menu
/// item's visibility) has no way to ask "who is signed in and what may they do?"
/// without attempting the action and catching the failure. `Principal` is the
/// longer-lived counterpart an application installs once, typically right
/// after a successful login dispatch, and reads from UI code to shape itself
/// instead: `bridge.currentPrincipal().hasRole("editor")`.
///
/// Deliberately **not** a process-wide global: the caller installs it on the
/// specific `Bridge` (or other session-scoped object) whose backend it came
/// from — see `Bridge::setPrincipal`/`Bridge::currentPrincipal`
/// (`core/bridge.hpp`) — rather than one ambient value shared by every backend
/// a process happens to hold.
///
/// @warning Populate this only from data the server actually returned (e.g. an
/// action's `Result`, such as a login's), never from a
/// client-side guess — the server remains the sole authority for what a
/// principal may do; this is a read-only cache of what it last told the
/// client, not a second, independently-decided permission set. Roles can
/// change server-side mid-session, so every dispatch is still authorized
/// there regardless of what a stale `Principal` says client-side; this only
/// shapes the UI, it never replaces server-side authorization.
struct Principal {
    /// @brief Verified identity (e.g. username), as returned by the server. Empty if signed out.
    std::string id;

    /// @brief Coarse-grained roles the app can gate UI on (e.g. `"editor"`, `"admin"`).
    std::vector<std::string> roles;

    /// @brief Free-form bag of string→string claims beyond `id`/`roles`.
    std::unordered_map<std::string, std::string> claims;

    /// @brief Returns `true` if `roles` contains @p role.
    /// @param role Role name to look for.
    /// @return `true` if @p role is present in `roles`.
    [[nodiscard]] bool hasRole(std::string_view role) const { return std::ranges::find(roles, role) != roles.end(); }
};

/// @brief Authorizes incoming actions on a `RemoteServer`.
///
/// Called before dispatch on **four** of the server's own envelope kinds, not only `execute`. A
/// `false` return causes the server to reply with `err|unauthorized` (the client
/// surfaces the error through the `.onError(...)` callback):
///
/// | Envelope | `modelType` | `actionType` |
/// |---|---|---|
/// | `execute`   | `env.modelType` | `env.actionType` |
/// | `instances` | `env.typeId`    | **empty** |
/// | `schemas`   | `env.typeId`    | **empty** |
/// | `deregister` | **empty**      | **empty** |
///
/// A server configured with the UI service (`ui::UiService`) also calls it for
/// that service's kinds, under the pseudo-model `ui`:
///
/// | Envelope | `modelType` | `actionType` |
/// |---|---|---|
/// | `ui-hello`, and `ui-fetch` of a public file | `ui` | `hello` |
/// | `ui-catalog` | `ui` | `catalog` |
/// | `ui-fetch` of any other file | `ui` | `fetch` |
///
/// and, to filter the catalog, with each screen's model types and action ids,
/// as `execute` would. See `docs/spec/ui/service.md`, "Authorisation".
///
/// A `deregister` names no type, so both ids are empty; its type-level call
/// is what lets a verifying authorizer refuse a release from a caller with no
/// valid token before the per-instance `authorizeInstance` check runs.
///
/// The two read channels are gated deliberately, so a deployer can refuse
/// enumeration or schema disclosure without refusing use -- `schemas` returns
/// field names, bounds, rules and the payload fingerprint of every action, so it
/// must not be reachable by a caller the server would not let execute.
///
/// **An implementation that switches or matches on `modelType` or `actionType`
/// must handle the empty case explicitly**, or it will hit its default arm on
/// exactly those verbs. Whether that fails open or closed is the implementation's
/// choice, but it has to be a choice.
///
/// Default implementation supplied by the framework is `AllowAllAuthorizer`. Real
/// deployments install a custom subclass that checks principal claims, action
/// permissions, rate limits, etc.
// NOLINTBEGIN(cppcoreguidelines-special-member-functions)
struct IAuthorizer {
    virtual ~IAuthorizer() = default;

    /// @brief Returns `true` if @p ctx is allowed to invoke @p actionType on @p modelType.
    ///
    /// @param ctx        Per-call session attached by the client.
    /// @param modelType  String id of the target model type, or **empty** for the
    ///                   `deregister` envelope.
    /// @param actionType String id of the action being invoked, or **empty** for
    ///                   the `instances`, `schemas` and `deregister` envelopes --
    ///                   see the table on this interface's own doc comment.
    /// @return `true` to allow dispatch, `false` to reject with `err|unauthorized`.
    [[nodiscard]] virtual bool authorize(const Context& ctx,
                                         // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
                                         std::string_view modelType, std::string_view actionType) const = 0;

    /// @brief Returns the authenticated principal for @p ctx, or `nullopt`.
    ///
    /// Called by `RemoteServer` after `authorize` succeeds. If it returns a
    /// value, the server overwrites `Context::principal` with it before dispatch,
    /// making the identity authoritative for model code that reads
    /// `session::current()`. The default returns `nullopt` — for authorizers that
    /// do not authenticate (e.g. `AllowAllAuthorizer`), `RemoteServer` **clears**
    /// `Context::principal` to the empty string before dispatch rather than
    /// passing the client's unverified claim through, so model code never sees an
    /// unauthenticated principal presented as authoritative. A verifying authorizer
    /// (`SigningAuthorizer`) overrides this to supply the token-derived identity.
    /// @param ctx Per-call session attached by the client.
    /// @return The verified principal to make authoritative, or `nullopt`.
    [[nodiscard]] virtual std::optional<std::string> authenticate([[maybe_unused]] const Context& ctx) const {
        return std::nullopt;
    }

    /// @brief What `admit` decides about one call: whether it may run, and
    ///        under which verified principal.
    struct Admission {
        /// `authorize`'s answer.
        bool allowed = false;
        /// `authenticate`'s answer: the principal to make authoritative, or
        /// `nullopt` when the authorizer cannot vouch for one.
        std::optional<std::string> principal;
    };

    /// @brief Authenticates and authorizes one call together.
    ///
    /// `RemoteServer` calls this once per `execute`, in place of
    /// `authenticate` and `authorize`, so both decisions come from one look at
    /// the session. The default calls `authenticate` and then `authorize`,
    /// which keeps an authorizer that overrides only those two exactly as it
    /// was, except that `authorize` is given a copy of @p ctx whose `principal`
    /// is the one `authenticate` returned (empty for `nullopt`), so a decision
    /// keyed on `ctx.principal` never reads the client's claim. A verifying authorizer overrides it to verify the
    /// token once and take both answers from that verification: a token that expires between two verifications cannot
    /// be judged valid by one and expired by the other.
    /// @param ctx        Per-call session attached by the client.
    /// @param modelType  String id of the target model type.
    /// @param actionType String id of the action being invoked.
    /// @return Whether the call may run, and the verified principal.
    [[nodiscard]] virtual Admission admit(const Context& ctx,
                                          // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
                                          std::string_view modelType, std::string_view actionType) const {
        auto principal = authenticate(ctx);
        if (principal.value_or(std::string{}) == ctx.principal) {
            return Admission{.allowed = authorize(ctx, modelType, actionType), .principal = std::move(principal)};
        }
        // `authorize` reads the principal the server is about to make authoritative, never the client's claim.
        Context verified = ctx;
        verified.principal = principal.value_or(std::string{});
        return Admission{.allowed = authorize(verified, modelType, actionType), .principal = std::move(principal)};
    }

    /// @brief Optional per-**instance** authorization hook — the multi-tenant gate.
    ///
    /// `authorize` sees only the model *type*, so it cannot answer "may this
    /// caller touch *this instance* (row)?". Model instances on a `RemoteServer`
    /// are addressable by guessable sequential ids, so without an ownership check
    /// any authenticated caller can `execute`/`deregister` against an id it did
    /// not create — a cross-tenant targeting gap. This hook closes it: when
    /// installed, `RemoteServer` consults it on every `execute` **and** every
    /// `deregister`, passing the id of the target instance and the principal
    /// recorded as its owner at `register` time (empty if the instance was
    /// registered by an unauthenticated caller or predates ownership tracking).
    ///
    /// The **default allows everything**, so an authorizer that does not override
    /// it — including `AllowAllAuthorizer` and a plain `SigningAuthorizer` — keeps
    /// the pre-existing behaviour exactly (no per-instance restriction). A
    /// deployer opts into ownership enforcement by overriding this, typically to
    /// compare @p ownerPrincipal against `ctx.principal`:
    /// @code
    /// bool authorizeInstance(const Context& ctx, std::string_view, std::string_view,
    ///                        uint64_t, std::string_view ownerPrincipal) const override {
    ///     return ownerPrincipal.empty() || ownerPrincipal == ctx.principal;
    /// }
    /// @endcode
    ///
    /// @param ctx            Per-call session (its `principal` is authoritative
    ///                       only if a verifying authorizer is installed).
    /// @param modelType      Target model type id (empty for `deregister`).
    /// @param actionType     Target action type id (empty for `deregister`).
    /// @param modelId        Numeric id of the target instance.
    /// @param ownerPrincipal Principal recorded as the instance's owner at
    ///                       `register` time; empty if none was recorded.
    /// @return `true` to allow the operation on this instance, `false` to reject.
    [[nodiscard]] virtual bool authorizeInstance([[maybe_unused]] const Context& ctx,
                                                 [[maybe_unused]] std::string_view modelType,
                                                 [[maybe_unused]] std::string_view actionType,
                                                 [[maybe_unused]] std::uint64_t modelId,
                                                 [[maybe_unused]] std::string_view ownerPrincipal) const {
        return true;
    }

    /// @brief Optional gate on model **creation** — bounds *who may create* an instance.
    ///
    /// `authorize` and `authorizeInstance` both act on an already-existing
    /// instance; neither can answer "may this caller create one at all?".
    /// `RemoteServer` consults this hook on every `register` envelope, after
    /// authenticating the caller (so @p ctx carries the *verified* principal,
    /// not the client's raw claim) and before constructing the instance. A
    /// `false` return replies `err "unauthorized"` and **no instance is
    /// created** — `ModelRegistryFactory::create` never runs.
    ///
    /// The **default allows everything**, so an authorizer that does not
    /// override it — including `AllowAllAuthorizer` and a plain
    /// `SigningAuthorizer` — keeps the pre-existing behaviour exactly (any
    /// reachable client may register any known model type). A deployer opts
    /// into bounding registration by overriding this, typically requiring
    /// authentication and/or restricting @p modelType:
    /// @code
    /// bool authorizeRegister(const Context& ctx, std::string_view modelType) const override {
    ///     return !ctx.principal.empty();  // only authenticated callers may register
    /// }
    /// @endcode
    ///
    /// @param ctx       Per-call session for the register envelope; its
    ///                  `principal` is already the verified identity when the
    ///                  authorizer authenticates (empty otherwise).
    /// @param modelType String id of the model type being registered.
    /// @return `true` to allow the registration, `false` to reject with
    ///         `err "unauthorized"`.
    [[nodiscard]] virtual bool authorizeRegister([[maybe_unused]] const Context& ctx,
                                                 [[maybe_unused]] std::string_view modelType) const {
        return true;
    }

    /// @brief Whether a job's principal may run the job's action, asked before every step.
    ///
    /// Nobody is signed in while a job runs, so @p ctx carries no token: the server vouches for its `principal`, the
    /// one the job was started for. The **default refuses**, because an authorizer that decides from the token's
    /// claims has none to decide from. One that reads its rights from the application's own tables answers as its
    /// `authorize` does. Specified in `docs/spec/core/jobs.md`, "Whose work it is".
    /// @param ctx        The step's session; its `principal` is the job's and its `token` is empty.
    /// @param modelType  The job's model type id.
    /// @param actionType The job's action id.
    /// @return `true` to run the step; `false` ends the job as failed.
    [[nodiscard]] virtual bool authorizeJob([[maybe_unused]] const Context& ctx,
                                            // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
                                            [[maybe_unused]] std::string_view modelType,
                                            [[maybe_unused]] std::string_view actionType) const {
        return false;
    }

    /// @brief Whether the caller is an operator of an action's jobs: may see everyone's, and pause, resume, cancel,
    ///        retry and dismiss them, and may act on the action's schedules.
    ///
    /// Asked on the server strand, for one action at a time, so a role may operate one module's jobs only. The
    /// **default refuses**, for `AllowAllAuthorizer` too: who may run every action must not thereby see everyone's
    /// jobs. Specified in `docs/spec/core/jobs.md`, "Who may do what".
    /// @param ctx        The caller's session; its `principal` is the verified one.
    /// @param modelType  The jobs' model type id.
    /// @param actionType The jobs' action id.
    /// @return `true` when the caller operates them.
    [[nodiscard]] virtual bool operatesJobs([[maybe_unused]] const Context& ctx,
                                            // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
                                            [[maybe_unused]] std::string_view modelType,
                                            [[maybe_unused]] std::string_view actionType) const {
        return false;
    }
};
// NOLINTEND(cppcoreguidelines-special-member-functions)

/// @brief Default authorizer that permits everything.
///
/// Wire it explicitly via `RemoteServer(pool, dispatcher, registry, allowAll)`
/// for documentation, or rely on the server's default (which uses this type).
struct AllowAllAuthorizer : IAuthorizer {
    /// @brief Permits every call.
    /// @param ctx        Ignored.
    /// @param modelType  Ignored.
    /// @param actionType Ignored.
    /// @return Always `true`.
    [[nodiscard]] bool authorize([[maybe_unused]] const Context& ctx,
                                 // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
                                 [[maybe_unused]] std::string_view modelType,
                                 [[maybe_unused]] std::string_view actionType) const override {
        return true;
    }

    /// @brief Permits every job's step.
    /// @param ctx        Ignored.
    /// @param modelType  Ignored.
    /// @param actionType Ignored.
    /// @return Always `true`.
    [[nodiscard]] bool authorizeJob([[maybe_unused]] const Context& ctx,
                                    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
                                    [[maybe_unused]] std::string_view modelType,
                                    [[maybe_unused]] std::string_view actionType) const override {
        return true;
    }
};

/// @brief Returns the process-wide allow-all authorizer (used as the default).
MORPH_API std::shared_ptr<IAuthorizer> allowAllAuthorizer();

namespace detail {

/// @brief Thread-local pointer to the `Context` for the currently dispatched action.
///
/// Installed by the backend around the model call — `LocalBackend::execute` on the
/// local path and `RemoteServer::dispatchExecute` on the remote path — via a
/// `ScopedContext` that clears it again on scope exit. `ActionDispatcher::dispatch`
/// itself does not touch this pointer. Models that opt in to session-aware logic
/// call `current()` to read it.
MORPH_API const Context*& tlsCurrent();

/// @brief RAII helper that sets the thread-local `Context` for its scope.
class ScopedContext {
public:
    /// @brief Installs @p ctx as the thread-local context until the scope exits.
    /// @param ctx Context whose address is stored; must outlive this object.
    explicit ScopedContext(const Context& ctx) : _prev{tlsCurrent()} { tlsCurrent() = &ctx; }
    /// @brief Restores the thread-local context that was active at construction.
    ~ScopedContext() { tlsCurrent() = _prev; }
    ScopedContext(const ScopedContext&) = delete;
    ScopedContext& operator=(const ScopedContext&) = delete;
    ScopedContext(ScopedContext&&) = delete;
    ScopedContext& operator=(ScopedContext&&) = delete;

private:
    const Context* _prev;
};

/// @brief Thread-local pointer to the `RunOrigin` of the currently dispatched action.
/// @return The slot; it holds null for a run the server gave no origin.
MORPH_API const RunOrigin*& tlsOrigin();

/// @brief RAII helper that sets the thread-local `RunOrigin` for its scope.
class ScopedOrigin {
public:
    /// @brief Installs @p origin until the scope exits.
    /// @param origin The origin, which must outlive this object; null for a run without one.
    explicit ScopedOrigin(const RunOrigin* origin) : _prev{tlsOrigin()} { tlsOrigin() = origin; }
    /// @brief Restores the origin that was active at construction.
    ~ScopedOrigin() { tlsOrigin() = _prev; }
    ScopedOrigin(const ScopedOrigin&) = delete;
    ScopedOrigin& operator=(const ScopedOrigin&) = delete;
    ScopedOrigin(ScopedOrigin&&) = delete;
    ScopedOrigin& operator=(ScopedOrigin&&) = delete;

private:
    const RunOrigin* _prev;
};

}  // namespace detail

/// @brief Returns the active `Context` for the in-progress action, or `nullptr` if none.
///
/// Models that don't need session data can ignore this entirely. Models that do
/// can read principal/locale/metadata without changing their `execute()` signature.
inline const Context* current() noexcept { return detail::tlsCurrent(); }

/// @brief Returns the server-set origin of the in-progress action, or `nullptr` if it has none.
///
/// A model that appends its own journal entries reads this to carry the origin onto them, since only entries written
/// through `IModelHolder::recordIfAttached` get it automatically.
/// @return The origin, valid until the action's current run on this thread ends; `nullptr` for an ordinary execute.
inline const RunOrigin* currentOrigin() noexcept { return detail::tlsOrigin(); }

}  // namespace morph::session
