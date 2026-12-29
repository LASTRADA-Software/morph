// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <compare>
#include <core/async/StopToken.hpp>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <format>
#include <functional>
#include <iterator>
#include <latch>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../attributes.hpp"
#include "../core/backend.hpp"
#include "../jobs/detail/runner.hpp"
#include "../journal/action_log.hpp"
#include "../session/session.hpp"
#include "../table/runtime.hpp"
#include "../util/datetime.hpp"
#include "../util/json_write.hpp"
#include "changes.hpp"
#include "completion.hpp"
#include "connection_writer.hpp"
#include "detail/change_coalescer.hpp"
#include "detail/owner_probe.hpp"
#include "detail/reply_router.hpp"
#include "detail/watch_table.hpp"
#include "effects.hpp"
#include "envelope_transport.hpp"
#include "logger.hpp"
#include "observability.hpp"
#include "owner_strand.hpp"
#include "procedure_types.hpp"
#include "profiler.hpp"
#include "timeout_scheduler.hpp"
#include "wire.hpp"

namespace morph::backend {

/// @brief Opt-in, connection-agnostic resource limits enforced by `RemoteServer`.
///
/// Every field defaults to `0`, meaning "unbounded": a default-constructed
/// policy applies no limit. Given as `ServerConfig::limits`, at construction.
/// See `docs/spec/core/backend.md`.
struct LimitPolicy {
    /// @brief Max wall-clock time a single `execute` may take before the server
    ///        sends an `err "timeout"` reply and discards the eventual strand
    ///        result. `0` = no timeout (today's behavior).
    ///
    /// A handler that succeeds after the timeout answered still tells the
    /// connections watching what it changed, the caller included, by event.
    ///
    /// An ordinary handler is never interrupted — it keeps running to
    /// completion on its strand, so this bounds the *caller's wait*, not the
    /// model. A handler returning `core::async::Task` is also asked to stop: its
    /// stop token is requested, and it unwinds at its next stop-aware
    /// `co_await` (see `docs/spec/core/coroutines.md`).
    std::chrono::milliseconds executeTimeout{0};

    /// @brief Max models this `RemoteServer` will hold live at once, across all
    ///        callers. A `register` beyond this cap replies `err "too many
    ///        models"`. `0` = unbounded (today's behavior).
    std::size_t maxLiveModels{0};

    /// @brief Max concurrent in-flight `execute` calls this server will accept
    ///        before replying `err "server busy"` instead of dispatching.
    ///        `0` = unbounded (today's behavior).
    std::size_t maxInFlightExecutes{0};
};

/// @brief Whether `RemoteServer` requires an `execute` body to carry every
///        field the action's served schema marks `required`.
///
/// The one mechanical check `morph::wire`'s published action-evolution policy
/// (docs/spec/core/wire.md, "Action-evolution policy") supports without
/// contradicting itself. The policy's first bullet — *"New fields must be
/// optional … so an older peer that omits them decodes cleanly"* — makes
/// optionality, and only optionality, the wire's marker for *may be absent*.
/// A field that is **not** optional therefore may not be absent, and the
/// lenient `fromJson` cannot notice when it is: an absent field is
/// default-constructed and an unknown one is dropped, so a client/server
/// rename (`amount` → `amountCents`) decodes to a zero-valued action that
/// `validate()` cannot tell from a legitimate zero.
///
/// @warning Not the default, and deliberately so. Turning it on rejects
/// payloads a pre-existing client sends today, which is a non-additive change
/// to the wire contract — precisely what the same policy says requires a
/// `kProtocolVersion` bump. Enabling it by default would break the policy in
/// the act of enforcing it. See docs/spec/core/wire.md, "Enforcing the policy".
enum class PayloadCompleteness : std::uint8_t {
    /// @brief Today's behaviour: the action codec's lenient decode is the only
    ///        gate, and a missing field is a default-constructed one.
    Lenient,
    /// @brief Reject an `execute` whose `body` omits a key the action's served
    ///        schema lists in `required`, with
    ///        `err "payload missing required field(s): …"`.
    RequireDeclaredFields,
};

namespace detail {

/// @brief Keyed 64-bit bijection that turns a monotonic counter into an
///        unguessable, non-sequential id.
///
/// Implements a 4-round Feistel network over two 32-bit halves. A Feistel
/// network is a bijection over its full domain for *any* round function —
/// that is what guarantees `RemoteServer` never hands out the same id twice
/// for two different counter values. What makes the permutation *opaque*
/// rather than merely "scrambled" is that each round's mixing function folds
/// in a secret round key drawn once, at construction, from
/// `std::random_device`: an *unkeyed* public mixing function would be
/// invertible by anyone reading the source, letting an attacker who observes
/// one id recover the counter and predict the next; the secret per-round keys
/// prevent that without needing the mixing function itself to be secret.
///
/// This is a self-contained reference construction (no external crypto
/// dependency), in the same spirit as the hand-rolled HMAC-SHA256 in
/// `session_auth.hpp`: adequate for the stated defence-in-depth goal (opaque
/// ids are not the authorization boundary — `IAuthorizer::authorizeInstance`
/// is), not a cryptographically-audited primitive.
class OpaqueIdGenerator {
public:
    /// @brief Draws four independent 32-bit round keys from `std::random_device`.
    OpaqueIdGenerator() {
        std::random_device rd;
        for (auto& key : _roundKeys) {
            // std::random_device::result_type is unsigned int on this platform's
            // standard library, so the cast below is a no-op here -- but the
            // standard does not guarantee that, so it stays for portability to a
            // standard library where result_type is wider than uint32_t.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wuseless-cast"
#endif
            key = static_cast<uint32_t>(rd());
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
        }
    }

    /// @brief Applies the keyed permutation to @p counter.
    ///
    /// Bijective over the full 64-bit domain: distinct @p counter values
    /// always produce distinct results (the Feistel structure guarantees
    /// this regardless of the round function), so a monotonically
    /// increasing, non-repeating @p counter can never yield a collision.
    /// @param counter Monotonic input, e.g. from an atomic counter.
    /// @return A 64-bit value that is a bijective function of @p counter.
    [[nodiscard]] uint64_t permute(uint64_t counter) const noexcept {
        auto lo = static_cast<uint32_t>(counter & 0xffffffffULL);
        auto hi = static_cast<uint32_t>(counter >> 32);
        for (const uint32_t roundKey : _roundKeys) {
            const uint32_t nextHi = lo;
            lo = hi ^ mix(lo, roundKey);
            hi = nextHi;
        }
        return (static_cast<uint64_t>(hi) << 32) | static_cast<uint64_t>(lo);
    }

private:
    /// @brief Keyed avalanche mix (fmix32-style) used as the Feistel round function.
    /// @param half Current 32-bit half being folded into the other half.
    /// @param key  This round's secret key.
    /// @return A well-mixed 32-bit value depending non-linearly on both @p half and @p key.
    [[nodiscard]] static uint32_t mix(uint32_t half, uint32_t key) noexcept {
        uint32_t val = half ^ key;
        val ^= val >> 16;
        val *= 0x7feb352dU;
        val ^= val >> 15;
        val *= 0x846ca68bU;
        val ^= val >> 16;
        return val;
    }

    std::array<uint32_t, 4> _roundKeys{};
};

}  // namespace detail

/// @brief Snapshot of a `RemoteServer`'s current health.
struct HealthStatus {
    /// @brief `true` if the server currently accepts and dispatches new work.
    bool ready;
    /// @brief Number of models currently registered on the server.
    std::size_t liveModels;
    /// @brief Number of executes currently dispatched but not yet replied.
    std::size_t inFlight;
};

/// @brief Callable that supplies the action log to attach to a newly
///        registered instance, given its model type and `contextKey`.
///
/// Return `nullptr` to register the instance with no log attached (e.g. for
/// model types or context keys the host app doesn't want journaled).
using LogProvider = std::function<std::shared_ptr<::morph::journal::IActionLog>(std::string_view modelType,
                                                                                std::string_view contextKey)>;

/// @brief What a `RemoteServer` knows about one connection that a service, not
///        core, decides: handed to `IEnvelopeService::handle` with each envelope.
///
/// A service sets a fact while answering an envelope it serves, and core reads
/// it later without parsing that service's bodies. The facts live as long as
/// the connection; a message handled without a connection (`cid` 0) is handed
/// fresh facts that are dropped after its reply.
struct ConnectionFacts {
    /// @brief Whether the connection negotiated server-sent events: its
    ///        `ui-hello` offered them and the UI service accepted.
    bool events = false;
    /// @brief The connection the envelope arrived on, while it is open; `0` for an envelope with no connection, or
    ///        one on a connection that is unknown or already closed. The server sets it before each call.
    ConnectionId cid = 0;
};

class RemoteServer;

/// @brief Envelope kinds a `RemoteServer` answers through an extension, such as
///        the UI service's `ui-*` kinds.
///
/// Core does not know the kinds a higher layer adds, and must not include that
/// layer. A server consults its services only for a kind it does not answer
/// itself, so a service cannot take over `execute`, `hello` or any other
/// built-in kind; a kind no service serves is still answered
/// `err "unknown envelope kind: <kind>"`. See `docs/spec/core/backend.md`,
/// "Envelope services".
class IEnvelopeService {
public:
    IEnvelopeService() = default;
    virtual ~IEnvelopeService() = default;
    IEnvelopeService(const IEnvelopeService&) = delete;
    IEnvelopeService& operator=(const IEnvelopeService&) = delete;
    IEnvelopeService(IEnvelopeService&&) = delete;
    IEnvelopeService& operator=(IEnvelopeService&&) = delete;

    /// @brief Whether this service answers @p kind.
    /// @param kind The envelope's `kind`.
    /// @return `true` to have `handle` answer it.
    [[nodiscard]] virtual bool serves(std::string_view kind) const = 0;

    /// @brief Answers one envelope of a kind `serves` accepted.
    ///
    /// Runs on the server strand, so it must not block. The server has already
    /// stamped the verified principal onto `request.session` (the client's
    /// claim is never seen here); authorising the request is the service's,
    /// through @p authorizer. A throw becomes an `err` reply whose text is
    /// redacted as `ServerConfig::errorText` says; a refusal the client should
    /// read is returned as an `err` reply, not thrown.
    /// @param request    The decoded envelope.
    /// @param authorizer The server's authoriser.
    /// @return The encoded reply envelope (`wire::encode`), addressed to
    ///         `request.callId`.
    [[nodiscard]] virtual std::string handle(const ::morph::wire::Envelope& request,
                                             const ::morph::session::IAuthorizer& authorizer) = 0;

    /// @brief Answers one envelope of a kind `serves` accepted, with the facts
    ///        of the connection it arrived on.
    ///
    /// What the server calls. A service that learns something about the
    /// connection, as the UI service learns that `ui-hello` negotiated events,
    /// overrides this one and records it in @p facts; the default forwards to
    /// the two-parameter `handle` and leaves @p facts alone. A service
    /// overriding only one of the two adds `using IEnvelopeService::handle;`,
    /// so the other is not hidden. Same thread and error rules as the
    /// two-parameter `handle`.
    /// @param request    The decoded envelope.
    /// @param authorizer The server's authoriser.
    /// @param facts      The connection's facts, which the service may set;
    ///                   fresh ones for a message handled without a connection.
    /// @return The encoded reply envelope (`wire::encode`), addressed to
    ///         `request.callId`.
    [[nodiscard]] virtual std::string handle(const ::morph::wire::Envelope& request,
                                             const ::morph::session::IAuthorizer& authorizer, ConnectionFacts& facts) {
        static_cast<void>(facts);
        return handle(request, authorizer);
    }

    /// @brief Hands the service its server, once, before the first envelope reaches any service.
    ///
    /// At the first service dispatch and not at construction: services are built before the server, and consumed by
    /// its constructor, where it cannot yet hand out a reference to itself. Weak, since the server owns its services.
    /// Runs on the server strand, so it must not block.
    /// @param server The server.
    virtual void bound(std::weak_ptr<RemoteServer> const& server) { static_cast<void>(server); }

    /// @brief Told that an open connection closed, once per connection.
    ///
    /// Runs on the server strand, so it must not block. A throw is logged and goes no further.
    /// @param cid The connection.
    virtual void connectionClosed(ConnectionId cid) { static_cast<void>(cid); }
};

/// @brief Everything about a `RemoteServer` that is configured rather than
///        learned: given once, at construction, and never changed.
///
/// The server reads these fields on its own strand and on its models' strands
/// without a lock, which is sound only because nothing writes them after the
/// constructor. A deployment that wants different limits constructs a
/// different server. See `docs/spec/core/backend.md`, "`ServerConfig`".
struct ServerConfig {
    /// @brief Opt-in resource limits. Default-constructed: unbounded.
    LimitPolicy limits{};

    /// @brief Consulted whenever an instance is constructed with a non-empty
    ///        `contextKey` — every `register` envelope, and every `attach` that
    ///        misses the shared directory and therefore creates the instance.
    ///
    /// `RemoteServer` owns the model instances of every remote client, so it is
    /// the only place that can attach an action log to them. Null: no instance
    /// gets a log. Runs on the server's strand.
    LogProvider logProvider;

    /// @brief Called with the server's health: once from the constructor, and
    ///        again, on the server's strand, whenever readiness changes
    ///        (`beginShutdown()`). Null: nothing is called.
    ///
    /// A deployment's transport can expose it over a probe endpoint; morph does
    /// not embed an HTTP server.
    std::function<void(const HealthStatus&)> healthHandler;

    /// @brief Oldest protocol version this server accepts in reply to
    ///        `"hello"`. Must not exceed `maxProtocolVersion`.
    std::uint32_t minProtocolVersion = ::morph::wire::kProtocolVersion;

    /// @brief Newest protocol version this server accepts in reply to
    ///        `"hello"`. Widen the range when a `kProtocolVersion` bump must keep
    ///        serving older clients through their deprecation window (see
    ///        docs/spec/core/wire.md, "Action-evolution policy").
    std::uint32_t maxProtocolVersion = ::morph::wire::kProtocolVersion;

    /// @brief Whether an `execute` body must carry every field the action's
    ///        served schema marks `required`. See `PayloadCompleteness` for why
    ///        `Lenient` is the default.
    PayloadCompleteness payloadCompleteness = PayloadCompleteness::Lenient;

    /// @brief Extensions that answer envelope kinds the server does not know
    ///        itself, consulted in order. Empty: none, and every unknown kind is
    ///        answered `err "unknown envelope kind: <kind>"`. A null entry is
    ///        refused by the constructor.
    std::vector<std::shared_ptr<IEnvelopeService>> services;

    /// @brief The options of the procedures that run on this server. Validated by the constructor.
    ::morph::procedure::ProcedureOptions procedures{};

    /// @brief How long a connection's changes are merged before they are sent
    ///        as one `changes` event.
    ///
    /// The window opens at the first change queued for the connection, and its
    /// queue is sent when the window closes, or at once when 256 keys are
    /// queued. Zero sends each fan-out's event at once, unmerged. Negative is
    /// refused by the constructor.
    std::chrono::milliseconds coalesceWindow{50};

    /// @brief The server's "now", read when it waits for an instant a model reported
    ///        (`BRIDGE_REGISTER_CHANGES_AT`). Empty: `morph::time::DateTime::now()`.
    ///
    /// A test supplies a clock it advances by hand, so a deadline passes without a sleep. The model reports its
    /// instants from the same clock.
    std::function<::morph::time::DateTime()> clock;

    /// @brief The longest the server sleeps before reading `clock` again while it waits for a reported instant.
    ///
    /// A system clock can be set and an injected one is advanced by a test, neither of which a sleep notices, so
    /// the instant is judged by reading `clock`, never by the length of the sleep. Not positive is refused by the
    /// constructor.
    std::chrono::milliseconds clockRecheck{1000};

    /// @brief Where a table's reply is built: the sort, the filter and the page of a `Table.<id>` action, after
    ///        the table's function has run on the model's strand. Null: the server's worker pool.
    ///
    /// A pool, so that a sort of many rows holds neither the model's strand nor the server's.
    std::shared_ptr<::morph::exec::IExecutor> tableWork;

    /// @brief What makes the server run jobs; absent, it runs none. Validated by the constructor. See
    ///        `RemoteServer::wakeJobs` for when the first step may start.
    std::optional<::morph::jobs::JobsConfig> jobs;

    /// @brief The server's one view cache: its bound, across every table, and the hook called where a view is
    ///        computed.
    ///
    /// A table's computed views (its sort and filter over one snapshot) are kept and read by every page, keyed
    /// fetch and watcher of the same sort and filter, until the rows or an order level change.
    ::morph::table::ViewCacheOptions views;

    /// @brief The text of the `err` reply sent for an exception the framework did not raise itself: one thrown by a
    ///        model, an authoriser, a model's constructor or an envelope service.
    ///
    /// Such a text is written for whoever reads the server's log, and may name a table, a path or an internal id,
    /// so it never crosses to the client as it is. The server logs it in full under a fresh reference, then calls
    /// this with the exception and that reference, and sends what it returns. Empty: `internal error (reference
    /// <reference>)`, or `action executed but was not recorded (reference <reference>)` for an
    /// `ActionRecordingError`. An `ActionRefusal`, and the framework's own errors about the request
    /// (`morph::model::detail::RequestError`, `ParseError`, `ValidationError`), keep their text and are not passed
    /// here.
    ///
    /// Runs on the thread that caught the exception, the server strand or a model's strand, so it must not block.
    /// A throw out of it is logged, and the default text is sent instead.
    std::function<std::string(std::exception const& error, std::string_view reference)> errorText;

    /// @brief Whether the server offers `wire::kCapabilityRawBody` in its
    ///        `"hello"` reply, and so writes bodies in the raw form to a
    ///        connection whose `"hello"` offered it too.
    ///
    /// `false`: the reply does not list it, and every message is written in the
    /// escaped form. Either way the server reads both forms. See "Raw JSON
    /// bodies" in docs/spec/core/wire.md.
    bool rawBody = true;

    /// @brief Whether the server lists `wire::kCapabilityBinaryFrames` in its
    ///        `"hello"` reply, saying its transport reads binary frames, and
    ///        tells a connection whose `"hello"` offered it too through
    ///        `ConnectionWriter::binaryFrames`.
    ///
    /// Every morph server transport reads both opcodes; turn this off for a
    /// transport that reads text frames only. See "Binary frames" in
    /// docs/spec/core/wire.md.
    bool binaryFrames = true;

    /// @brief The application release this server is, and the client releases it accepts.
    ///
    /// Stated in the `"hello"` reply. A client the policy refuses is answered with the refusal, and so is everything
    /// it sends on that connection afterwards, until a `"hello"` it sends is accepted. A connection that sends no
    /// `"hello"` is served unchecked: the check tells an honest client to update, and is no access control. Absent:
    /// nothing is stated or checked. See docs/spec/core/release.md.
    std::optional<::morph::release::Agreement> release;
};

/// @brief Server-side message handler that owns model instances and dispatches actions.
///
/// `RemoteServer` receives JSON envelopes (`morph::wire::Envelope`) from any
/// transport (WebSocket, in-process simulation, …) and executes the corresponding
/// model operations via an `ActionDispatcher`. Authorization is delegated to an
/// `IAuthorizer` that defaults to allow-all.
///
/// @par One owner
/// The server's state — the instance registry, the connection scopes, the
/// in-flight count, readiness — belongs to one strand over the worker pool, the
/// *server strand*, and is touched only in its tasks. Every public verb posts
/// to it. An `execute` is admitted there and then posted to its model's own
/// strand, so for one model the order `handle()` was called in is the order the
/// model runs them: both hops are strands, and a strand runs in post order.
/// Configuration is a `ServerConfig`, fixed at construction.
///
/// @par Heap allocation requirement
/// `RemoteServer` **must** be heap-allocated via `std::make_shared`. Every task
/// it posts captures `shared_from_this()`, so the server outlives its queued
/// work however the last external reference is dropped.
///
/// @par Wire format
/// All requests and replies are encoded as `morph::wire::Envelope` JSON. See
/// `wire.hpp` for the field semantics. The `kind` field is the discriminator.
class RemoteServer : public std::enable_shared_from_this<RemoteServer> {
public:
    /// @brief Alias of `morph::backend::LogProvider`, the type of
    ///        `ServerConfig::logProvider`.
    using LogProvider = ::morph::backend::LogProvider;

    /// @brief Constructs a server backed by @p workerPool with allow-all
    ///        authorization and a default `ServerConfig`.
    ///
    /// @param workerPool Pool the server strand and every model strand run on.
    ///                   Borrowed, not owned: it must outlive this server and
    ///                   keep running until teardown completes (see
    ///                   `docs/spec/concurrency_and_lifetimes.md`, "Destruction
    ///                   ordering").
    /// @param dispatcher Action dispatcher; defaults to the process-level
    ///                   singleton. Borrowed: destroy it after the worker
    ///                   pool has drained, because in-flight runs keep the
    ///                   server, and through it the dispatcher, alive past
    ///                   the owner's last reference to the server.
    /// @param registry   Model factory registry; defaults to the process-level
    ///                   singleton. Borrowed on the same terms as
    ///                   @p dispatcher: destroy it after the worker pool has
    ///                   drained.
    /// @throws morph::model::EffectsRegistrationError if the process's record
    ///         and effects declarations are invalid: the server reads them
    ///         here, so such a server is never constructed.
    explicit RemoteServer(::morph::exec::IExecutor& workerPool MORPH_LIFETIMEBOUND,
                          ::morph::model::detail::ActionDispatcher& dispatcher MORPH_LIFETIMEBOUND =
                              ::morph::model::detail::defaultDispatcher(),
                          ::morph::model::detail::ModelRegistryFactory& registry MORPH_LIFETIMEBOUND =
                              ::morph::model::detail::defaultRegistry())
        : RemoteServer{workerPool, ::morph::session::allowAllAuthorizer(), ServerConfig{}, dispatcher, registry} {}

    /// @brief Constructs a server with a custom authorizer and a default
    ///        `ServerConfig`.
    ///
    /// @param workerPool Pool the server's strands run on. Borrowed, on the
    ///                   same terms as the constructor above.
    /// @param authorizer Authorizer consulted for every envelope that makes an
    ///                   authorization decision; null means allow-all.
    /// @param dispatcher Action dispatcher; defaults to the process-level
    ///                   singleton. Borrowed: destroy it after the worker
    ///                   pool has drained, because in-flight runs keep the
    ///                   server, and through it the dispatcher, alive past
    ///                   the owner's last reference to the server.
    /// @param registry   Model factory registry; defaults to the process-level
    ///                   singleton. Borrowed on the same terms as
    ///                   @p dispatcher: destroy it after the worker pool has
    ///                   drained.
    /// @throws morph::model::EffectsRegistrationError if the process's record
    ///         and effects declarations are invalid: the server reads them
    ///         here, so such a server is never constructed.
    RemoteServer(::morph::exec::IExecutor& workerPool MORPH_LIFETIMEBOUND,
                 std::shared_ptr<::morph::session::IAuthorizer> authorizer,
                 ::morph::model::detail::ActionDispatcher& dispatcher MORPH_LIFETIMEBOUND =
                     ::morph::model::detail::defaultDispatcher(),
                 ::morph::model::detail::ModelRegistryFactory& registry MORPH_LIFETIMEBOUND =
                     ::morph::model::detail::defaultRegistry())
        : RemoteServer{workerPool, std::move(authorizer), ServerConfig{}, dispatcher, registry} {}

    /// @brief Constructs a server with allow-all authorization and @p config.
    ///
    /// @param workerPool Pool the server's strands run on. Borrowed, on the
    ///                   same terms as the first constructor.
    /// @param config     Limits, log provider, health handler, protocol range
    ///                   and payload rule, fixed for the server's life.
    /// @param dispatcher Action dispatcher; defaults to the process-level
    ///                   singleton. Borrowed: destroy it after the worker
    ///                   pool has drained, because in-flight runs keep the
    ///                   server, and through it the dispatcher, alive past
    ///                   the owner's last reference to the server.
    /// @param registry   Model factory registry; defaults to the process-level
    ///                   singleton. Borrowed on the same terms as
    ///                   @p dispatcher: destroy it after the worker pool has
    ///                   drained.
    /// @throws std::invalid_argument if `config.minProtocolVersion` exceeds
    ///         `config.maxProtocolVersion`, `config.services` holds a null
    ///         entry, or `config.procedures.validate()` refuses the procedure options.
    /// @throws morph::model::EffectsRegistrationError if the process's record
    ///         and effects declarations are invalid: the server reads them
    ///         here, so such a server is never constructed.
    RemoteServer(::morph::exec::IExecutor& workerPool MORPH_LIFETIMEBOUND, ServerConfig config,
                 ::morph::model::detail::ActionDispatcher& dispatcher MORPH_LIFETIMEBOUND =
                     ::morph::model::detail::defaultDispatcher(),
                 ::morph::model::detail::ModelRegistryFactory& registry MORPH_LIFETIMEBOUND =
                     ::morph::model::detail::defaultRegistry())
        : RemoteServer{workerPool, ::morph::session::allowAllAuthorizer(), std::move(config), dispatcher, registry} {}

    /// @brief Constructs a server with a custom authorizer and @p config.
    ///
    /// Calls `config.healthHandler`, if set, once, before returning, with the
    /// initial status (ready, nothing registered, nothing in flight).
    ///
    /// @param workerPool Pool the server's strands run on. Borrowed, on the
    ///                   same terms as the first constructor.
    /// @param authorizer Authorizer consulted for every envelope that makes an
    ///                   authorization decision; null means allow-all.
    /// @param config     Limits, log provider, health handler, protocol range
    ///                   and payload rule, fixed for the server's life.
    /// @param dispatcher Action dispatcher; defaults to the process-level
    ///                   singleton. Borrowed: destroy it after the worker
    ///                   pool has drained, because in-flight runs keep the
    ///                   server, and through it the dispatcher, alive past
    ///                   the owner's last reference to the server.
    /// @param registry   Model factory registry; defaults to the process-level
    ///                   singleton. Borrowed on the same terms as
    ///                   @p dispatcher: destroy it after the worker pool has
    ///                   drained.
    /// @throws std::invalid_argument if `config.minProtocolVersion` exceeds
    ///         `config.maxProtocolVersion`, `config.services` holds a null
    ///         entry, or `config.procedures.validate()` refuses the procedure options.
    /// @throws morph::model::EffectsRegistrationError if the process's record
    ///         and effects declarations are invalid: the server reads them
    ///         here, so such a server is never constructed.
    RemoteServer(::morph::exec::IExecutor& workerPool MORPH_LIFETIMEBOUND,
                 std::shared_ptr<::morph::session::IAuthorizer> authorizer, ServerConfig config,
                 ::morph::model::detail::ActionDispatcher& dispatcher MORPH_LIFETIMEBOUND =
                     ::morph::model::detail::defaultDispatcher(),
                 ::morph::model::detail::ModelRegistryFactory& registry MORPH_LIFETIMEBOUND =
                     ::morph::model::detail::defaultRegistry())
        : _strand{workerPool},
          _strands{std::make_shared<::morph::exec::detail::ModelStrands>(workerPool)},
          _dispatcher{dispatcher},
          _registry{registry},
          _authorizer{authorizer ? std::move(authorizer) : ::morph::session::allowAllAuthorizer()},
          _config{validated(std::move(config))},
          _executeTimeouts{_config.limits.executeTimeout.count() > 0
                               ? std::make_unique<::morph::async::detail::TimeoutScheduler>()
                               : nullptr},
          _settle{std::make_shared<::morph::exec::OwnerStrand>(workerPool)},
          _views{::morph::table::makeViewCache(_config.views)},
          _tableRuntime{
              .work = _config.tableWork != nullptr ? _config.tableWork.get() : &workerPool,
              .views = _views.get(),
              .settle = _settle.get(),
              .settleKeep =
                  std::make_shared<std::pair<std::shared_ptr<void const>, std::shared_ptr<void const>> const>(_settle,
                                                                                                              _views),
              .schemaOf = [&dispatcher](std::string_view action) {
                  // A description names an edit action by its id alone: the first model registering the id
                  // serves its schema.
                  std::vector<std::string> const models = dispatcher.modelsOf(action);
                  return models.empty() ? std::string{} : dispatcher.actionSchema(models.front(), action);
              }} {
        // The first read of the record and effects registries: an invalid
        // declaration fails the server's construction rather than its first
        // successful execute, whose changes are derived from them.
        static_cast<void>(::morph::effects::detail::resolved());
        if (_config.healthHandler) {
            _config.healthHandler(HealthStatus{.ready = true, .liveModels = 0, .inFlight = 0});
        }
        if (_config.jobs) {
            _jobHost = std::make_shared<JobHost>(_config, dispatcher);
            _jobs = std::make_shared<::morph::jobs::detail::Runner>(*_config.jobs, _jobHost, workerPool);
        }
    }

    RemoteServer(const RemoteServer&) = delete;
    RemoteServer& operator=(const RemoteServer&) = delete;
    RemoteServer(RemoteServer&&) = delete;
    RemoteServer& operator=(RemoteServer&&) = delete;

    /// @brief Ends the server's timers, then closes the server strand, before any other member goes.
    ///
    /// The timers come first: their thread holds no reference to the server, so it may be inside a callback that
    /// posts to the strand. Ending them waits for that callback, and none starts afterwards, so once this returns the
    /// timer thread posts nothing more to the worker pool. Every other task the server posts holds the server, so
    /// nothing of it is still queued here; a timer's task, which holds the server weakly, is dropped by the close.
    /// Closing waits for a task still running on another thread and returns at once from inside the server's own last
    /// task.
    ~RemoteServer() {
        if (_jobs) {
            _jobs->stopTimers();
        }
        _executeTimeouts.reset();
        _strandTimer.reset();
        _strand.seal();
        _strand.close();
        // A resolve still queued on an outside `tableWork` delivers to a closed strand, which drops it.
        _settle->close();
    }

    /// @brief Asynchronously processes a JSON `Envelope` and calls @p reply with the response.
    ///
    /// Decodes on the calling thread and posts the envelope to the server
    /// strand. @p reply is called exactly once, from a pool thread: the server
    /// strand's, or, for an `execute`, the model strand's (or the I/O loop's,
    /// when a `LimitPolicy::executeTimeout` answers first).
    ///
    /// Callable from any thread. For one connection, calls made one after the
    /// other on one thread are handled in that order.
    ///
    /// @param msg   JSON-encoded `morph::wire::Envelope` (via `wire::encode`).
    /// @param reply Callback invoked with the JSON-encoded reply envelope.
    void handle(std::string msg, std::function<void(std::string)> reply) {
        startJobs();
        handleImpl(std::move(msg), std::move(reply), 0);
    }

    /// @brief Like `handle(msg, reply)`, but additionally attributes any
    ///        `register` decoded from @p msg to a connection scope.
    ///
    /// A `register` processed under a non-zero @p cid records the new model in
    /// that connection's scope, so a later `closeConnection(cid)` reclaims it.
    /// Passing `cid == 0` is exactly the unscoped, two-argument `handle()` —
    /// nothing is recorded and nothing is ever cleaned up automatically.
    ///
    /// Callable from any thread, on the same terms as `handle(msg, reply)`.
    ///
    /// @param msg   JSON-encoded `morph::wire::Envelope` (via `wire::encode`).
    /// @param reply Callback invoked with the JSON-encoded reply envelope.
    /// @param cid   Connection scope to attribute a `register` in @p msg to;
    ///              `0` means unscoped.
    void handle(std::string msg, std::function<void(std::string)> reply, ConnectionId cid) {
        startJobs();
        handleImpl(std::move(msg), std::move(reply), cid);
    }

    /// @brief Runs an execute on behalf of server-side code, with an origin its journal entry records.
    ///
    /// For a service acting for a client: @p env carries that client's session, and every check an execute from a
    /// transport gets applies to it. It runs unscoped, so it is not attributed to a connection and is not cancellable,
    /// and it leaves every connection's principal baseline alone. No transport reaches this: the origin exists only
    /// as this parameter, so a client cannot set or remove it.
    ///
    /// Callable from any thread. Runs on the server strand, then the instance's strand.
    /// @param env    The `execute` envelope. `kind` is set to `execute`.
    /// @param origin What started it.
    /// @param reply  Called with the JSON-encoded reply envelope, once, from a pool thread.
    void executeWithOrigin(::morph::wire::Envelope env, ::morph::session::RunOrigin origin,
                           std::function<void(std::string)> reply) {
        env.kind = "execute";
        _strand.postTask([self = shared_from_this(), env = std::move(env), origin = std::move(origin),
                          reply = std::move(reply)]() mutable {
            try {
                self->dispatchExecute(env, reply, 0, std::move(origin));
            } catch (...) {
                reply(::morph::wire::encode(
                    self->failureReply(std::current_exception(), env.callId, callFields(kLogError, env))));
            }
        });
    }

    /// @brief Processes a control `Envelope` on the server strand and returns
    ///        its reply, blocking the caller until it has one.
    ///
    /// For `register`, `deregister`, `attach`, `assign`, `instances`, `schemas`
    /// and `hello` — the synchronous control path `SimulatedRemoteBackend`
    /// uses. Runs inline when the caller is already on the server strand;
    /// otherwise posts and waits. `execute` is rejected up front with an `err`
    /// reply: its reply is produced later, on the model's strand.
    ///
    /// Callable from a pool thread, including one inside a running action (a
    /// handler registered from an action handler): the server strand then runs
    /// on another pool thread while this one waits. So the pool needs a thread
    /// free for it — a one-thread pool calling this from inside its own task,
    /// or every pool thread blocked here at once, never gets its reply. See
    /// docs/spec/concurrency_and_lifetimes.md, "Synchronous re-entry".
    ///
    /// @param msg JSON-encoded `morph::wire::Envelope` (via `wire::encode`).
    /// @return JSON-encoded reply envelope.
    std::string handleInline(const std::string& msg) { return handleInline(msg, 0); }

    /// @brief Like `handleInline(msg)`, but additionally attributes any
    ///        `register` decoded from @p msg to a connection scope.
    ///
    /// The synchronous counterpart to the scoped `handle(msg, reply, cid)`
    /// overload, on the same terms as the one-argument `handleInline`.
    /// Passing `cid == 0` is exactly the unscoped overload above.
    ///
    /// @param msg JSON-encoded `morph::wire::Envelope` (via `wire::encode`).
    /// @param cid Connection scope to attribute a `register` in @p msg to;
    ///            `0` means unscoped.
    /// @return JSON-encoded reply envelope.
    std::string handleInline(const std::string& msg, ConnectionId cid) {
        Decoded decoded = decodeEnvelope(msg);
        if (decoded.env && decoded.env->kind == "execute") {
            return ::morph::wire::encode(::morph::wire::makeErr(
                "handleInline does not support execute (reply is asynchronous)", decoded.env->callId));
        }
        std::string out;
        std::function<void(std::string)> capture = [&out](std::string reply) noexcept { out = std::move(reply); };
        if (_strand.runningHere()) {
            dispatchDecoded(std::move(decoded), capture, cid);
            return out;
        }
        std::latch done{1};
        _strand.postTask([self = shared_from_this(), &decoded, &capture, cid, &done] {
            // Counted down however the dispatch ends, so the caller is never
            // left waiting on a task that threw.
            try {
                self->dispatchDecoded(std::move(decoded), capture, cid);
            } catch (...) {
                done.count_down();
                throw;
            }
            done.count_down();
        });
        done.wait();
        return out;
    }

    /// @brief Opens a new connection scope and returns its id.
    ///
    /// Call once per accepted transport connection (e.g. from a WebSocket
    /// server's "new connection" callback). The returned id is never `0`, so
    /// it can always be distinguished from the reserved "unscoped" value. Pass
    /// it to the scoped `handle(msg, reply, cid)` overload for every message
    /// received on that connection, and to `closeConnection(cid)` once the
    /// connection is gone.
    ///
    /// Callable from any thread. The id is drawn at once; the scope is opened
    /// on the server strand, before any `handle()` the same thread makes next.
    /// @return A fresh, non-zero `ConnectionId`.
    [[nodiscard]] ConnectionId openConnection() {
        MORPH_ZONE("RemoteServer::openConnection");
        ConnectionId const cid{_nextConnectionId.fetch_add(1) + 1};
        _strand.postTask([self = shared_from_this(), cid] {
            self->noteOwner("RemoteServer::openConnection");
            self->_connectionScopes.try_emplace(cid);
        });
        return cid;
    }

    /// @brief Reclaims every model still registered under @p cid, then drops the scope.
    ///
    /// Call once the transport observes the connection is gone (disconnect,
    /// close, error). Releases exactly as many references as this connection
    /// held, exactly as an explicit `deregister` would, then drops the scope
    /// itself. A *private* instance (count 1, no directory entry) is erased
    /// outright, so a later `execute` against its id replies
    /// `err "model not found"`; a *shared* instance another connection is still
    /// attached to survives, and an `execute` against it still succeeds — see
    /// `InstanceDirectory::release`'s `retained` outcome.
    ///
    /// Idempotent: `cid == 0`, an unknown `cid`, or a `cid` already closed is a
    /// no-op. Deliberately does **not** consult `IAuthorizer` — this is the
    /// server's own housekeeping in reaction to a transport-level event, not
    /// an action attributable to any caller (see docs/spec/core/backend.md).
    ///
    /// Safe while a model in the scope has an `execute` in flight: the model
    /// strand's task holds its own `shared_ptr` to the model holder, so erasing
    /// the registry entry here only prevents *new* lookups (see
    /// docs/spec/concurrency_and_lifetimes.md).
    ///
    /// Callable from any thread; runs on the server strand, before any
    /// `handle()` the same thread makes next.
    /// @param cid Connection scope to close, as returned by `openConnection()`.
    void closeConnection(ConnectionId cid) {
        if (cid == 0) {
            return;
        }
        _strand.postTask([self = shared_from_this(), cid] { self->closeConnectionHere(cid); });
    }

    /// @brief Hands the server the transport's writer for connection @p cid,
    ///        through which `post` reaches it.
    ///
    /// Replaces any writer @p cid already has, keeping a `resync` the
    /// connection is owed. Kept only while the connection
    /// is open: a writer for `0`, for an unknown `cid` or for one already
    /// closed is dropped, and `closeConnection(cid)` drops it. A writer whose
    /// `write` is empty removes the connection's writer.
    ///
    /// Callable from any thread; runs on the server strand, after an
    /// `openConnection()` and before any `post` the same thread makes next.
    /// @param cid    Connection, as returned by `openConnection()`.
    /// @param writer The connection's writer and its backlog read.
    void setConnectionWriter(ConnectionId cid, ConnectionWriter writer) {
        if (cid == 0) {
            return;
        }
        _strand.postTask([self = shared_from_this(), cid, writer = std::move(writer)]() mutable {
            self->noteOwner("RemoteServer::setConnectionWriter");
            if (!self->_connectionScopes.contains(cid)) {
                return;
            }
            if (!writer.write) {
                self->discardChanges(cid);
                self->_writers.erase(cid);
                return;
            }
            // A resync already owed stays owed: the events it stands for were
            // held back from the connection, not from the writer it had then.
            self->_writers[cid].writer = std::move(writer);
        });
    }

    /// @brief Writes @p envelope to connection @p cid, unless its reader has
    ///        fallen behind.
    ///
    /// On the server strand, while the connection's `backlog()` exceeds
    /// `kEventBacklogHigh`, the envelope is dropped and the connection is owed
    /// one `resync` event, which `connectionDrained(cid)` sends. Until then
    /// every later envelope is dropped too, so the `resync` is the next thing
    /// the connection is sent after the hold-back began. Replies do not pass
    /// through here and are never held back.
    ///
    /// Dropped as well: an envelope larger than `wire::kMaxEnvelopeBytes`
    /// (counted as `Metric::eventOversize`), and one for a connection with no
    /// writer — `0`, unknown, or closed. A `write` or `backlog` that throws
    /// is caught on the strand, and the envelope is not written.
    ///
    /// Callable from any thread. Envelopes one thread posts to one connection
    /// are written in that order.
    /// @param cid      Connection to write to.
    /// @param envelope The encoded envelope (via `wire::encode`).
    void post(ConnectionId cid, std::string envelope) {
        if (oversized(cid, envelope)) {
            return;
        }
        if (cid == 0) {
            return;
        }
        _strand.postTask([self = shared_from_this(), cid, envelope = std::move(envelope)]() mutable {
            self->postHere(cid, std::move(envelope));
        });
    }

    /// @brief Tells the server that connection @p cid's backlog has fallen
    ///        below `kEventBacklogLow`.
    ///
    /// What a transport calls when it has written enough of what it holds. If
    /// `post` held an event back since the last drain, the connection is sent
    /// one `resync` event (`wire::makeEvent(wire::kResyncTopic, "{}")`), meaning
    /// everything it watches may have changed, and events flow again.
    /// Otherwise nothing is sent. The drain, not a later write, sends it, so a
    /// connection that only listens still receives it.
    ///
    /// Callable from any thread, the transport's included; it only posts to
    /// the server strand.
    /// @param cid Connection whose backlog drained.
    void connectionDrained(ConnectionId cid) {
        if (cid == 0) {
            return;
        }
        _strand.postTask([self = shared_from_this(), cid] { self->connectionDrainedHere(cid); });
    }

    /// @brief Whether connection @p cid negotiated server-sent events.
    ///
    /// Server strand only: call it from a task on `strand()`; a debug build
    /// asserts that. The answer is what the UI service recorded when the
    /// connection's `ui-hello` offered events, and stays until the connection
    /// closes; a reconnect is a new connection and negotiates again.
    /// @param cid Connection, as returned by `openConnection()`.
    /// @return `true` once the connection negotiated events; `false` for `0`,
    ///         an unknown connection or a closed one.
    [[nodiscard]] bool eventsNegotiated(ConnectionId cid) const {
        assert(_strand.runningHere() && "RemoteServer::eventsNegotiated runs on the server strand");
        auto const found = _facts.find(cid);
        return found != _facts.end() && found->second.events;
    }

    /// @brief The topics each open connection watches.
    ///
    /// Server strand only: call it from a task on `strand()`; a debug build
    /// asserts that. Filled by the `watch` and `unwatch` kinds, and emptied for
    /// a connection when it closes or a write to it fails.
    /// @return The watch table, valid for the server's life.
    [[nodiscard]] detail::WatchTable const& watchTable() const {
        assert(_strand.runningHere() && "RemoteServer::watchTable runs on the server strand");
        return _watches;
    }

    /// @brief Tells every connection watching what @p changes names that it
    ///        changed, as one `changes` event per connection.
    ///
    /// Server strand only: call it from a task on `strand()`; a debug build
    /// asserts that. A successful `execute` posts its changes here.
    ///
    /// A record topic, and the instance topic of a keyed shared instance, go
    /// to every connection watching them, @p caller included: the caller
    /// may never see its own reply (it timed out, the client discarded it, or
    /// it went to an offline replay). An instance is matched by the directory
    /// key it holds now, so one an `assign` keyed while its execute ran
    /// reaches that key's watchers. A private instance's topic goes to every
    /// connection whose scope holds that instance, which needs no watch, and
    /// to no other. A connection that has not negotiated events is sent
    /// nothing.
    ///
    /// Each recipient's watches are then re-authorised by the rule that
    /// admitted them (`reauthorise`): a topic whose watch fails is dropped
    /// from the table and from the event, and a connection that lost any
    /// watch is sent one `resync` (`sendResync`), after whatever it had queued. A
    /// record registered with `morph::record::privateKeys` reaches a principal
    /// other than @p callerPrincipal without its keys.
    ///
    /// What is left is queued on the connection (`detail::ChangeCoalescer`),
    /// not sent: the queue is merged for `ServerConfig::coalesceWindow` from
    /// its first change, or until `detail::kCoalesceKeyLimit` keys are queued,
    /// and then sent as one `changes` event through `post`'s backlog hold-back
    /// and size cap. Nothing is queued for a connection with no writer, or one
    /// held back behind its backlog, which its drain's `resync` covers.
    /// @param changes         What one execute changed, from `effects::deriveChanges`.
    /// @param caller          Connection the execute arrived on; `0` for unscoped.
    /// @param callerPrincipal The execute's verified principal; empty when none was.
    void fanOut(::morph::effects::Changes changes, ConnectionId caller, std::string_view callerPrincipal) {
        assert(_strand.runningHere() && "RemoteServer::fanOut runs on the server strand");
        noteOwner("RemoteServer::fanOut");
        tellObservers(changes);
        fanOutEvents(std::move(changes), caller, callerPrincipal);
    }

    /// @brief Reports a change to rows of @p record that no execute made. Callable from any thread.
    ///
    /// The change is built as an execute's is: the record's derived records are added whole, and more than
    /// `effects::kMaxChangeKeys` keys become a whole-type change. It is posted to the server strand and fanned out
    /// with no caller, as a time fact's is, except that the change observers are not told: an arrival never
    /// invalidates the cache that announced it.
    /// @param record The record's wire name.
    /// @param keys   The changed rows' keys as raw JSON; absent for the whole type.
    /// @return Nothing, or why the record was refused (`"unregistered record: <name>"`); then nothing is sent.
    std::expected<void, std::string> announce(std::string_view record,
                                              std::optional<std::vector<glz::raw_json>> keys) {
        auto const& resolved = ::morph::effects::detail::resolved();
        if (resolved.recordNamed(record) == nullptr) {
            return std::unexpected("unregistered record: " + std::string{record});
        }
        std::string const name{record};
        ::morph::effects::Changes changes;
        ::morph::effects::detail::addRecordChange(changes, name, std::move(keys));
        ::morph::effects::detail::addDerivedChanges(resolved, name, changes);
        _strand.postTask([self = shared_from_this(), changes = std::move(changes)]() mutable {
            self->fanOutEvents(std::move(changes), 0, std::string_view{});
        });
        return {};
    }

    /// @brief Tells @p observer of every change an execute or a time fact derives, and gives it the server's
    ///        announce sink.
    ///
    /// The application calls it after constructing the server. The observer is called on the server strand,
    /// before the change's events are queued; the sink holds the server weakly and calls `announce`.
    /// @param observer The observer, such as a `table::LevelCache`; null is ignored.
    void attach(std::shared_ptr<::morph::effects::IChangeObserver> observer) {
        if (observer == nullptr) {
            return;
        }
        observer->bind(
            [weak = weak_from_this()](std::string_view record, std::optional<std::vector<glz::raw_json>> keys) {
                if (auto const self = weak.lock()) {
                    std::ignore = (self->announce(record, std::move(keys)));
                }
            });
        _strand.postTask([self = shared_from_this(), observer = std::move(observer)]() mutable {
            self->_observers.push_back(std::move(observer));
        });
    }

    /// @brief The server's view cache's counters. Callable from any thread.
    /// @return What the cache has done, and the bytes it holds.
    [[nodiscard]] ::morph::table::ViewCacheStats viewStats() const { return ::morph::table::viewCacheStats(*_views); }

private:
    /// @brief Tells the change observers. On the server strand.
    /// @param changes What changed.
    void tellObservers(::morph::effects::Changes const& changes) {
        // Before any event is queued: a client that refetches because of the event reads what the observers left.
        for (auto const& observer : _observers) {
            try {
                observer->changed(changes);
            } catch (std::exception const& exc) {
                ::morph::log::logError(::morph::log::LogFields{.category = kLogFanOut},
                                       "[fanOut] an observer failed: {}", exc.what());
            } catch (...) {
                ::morph::log::logError(::morph::log::LogFields{.category = kLogFanOut},
                                       "[fanOut] an observer failed: unknown exception");
            }
        }
    }

    /// @brief Which sessions a change is told to; empty: every one that may watch it.
    using Audience = std::function<bool(::morph::session::Context const&)>;

    /// @brief Tells the job's principal and its operators, and nobody else, that a job or a schedule changed. On the
    ///        server strand.
    /// @param notice What changed.
    void tellOfJob(::morph::jobs::detail::Notice const& notice) {
        try {
            auto changes = ::morph::jobs::detail::changesOf(notice);
            if (changes.empty()) {
                return;
            }
            tellObservers(changes);
            fanOutEvents(std::move(changes), 0, {}, [&](::morph::session::Context const& watcher) {
                return watcher.principal == notice.principal ||
                       _authorizer->operatesJobs(watcher, notice.kind.modelType, notice.kind.actionType);
            });
        } catch (std::exception const& error) {
            ::morph::log::logError(::morph::log::LogFields{.category = kLogFanOut},
                                   "[jobs] the change of {} was not told: {}", notice.id, error.what());
        }
    }

    /// @brief `fanOut` without the observers: the events of @p changes. On the server strand.
    /// @param changes         What changed.
    /// @param caller          Connection the execute arrived on; `0` for none.
    /// @param callerPrincipal The execute's verified principal; empty when none.
    /// @param audience        Whom the records are told to.
    void fanOutEvents(::morph::effects::Changes changes, ConnectionId caller, std::string_view callerPrincipal,
                      Audience const& audience = {}) {
        askTimeFactsNamedIn(changes);
        std::map<ConnectionId, FanOutShare> shares;
        for (std::size_t idx = 0; idx < changes.records.size(); ++idx) {
            // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access): idx < size().
            for (ConnectionId const cid : _watches.watchersOf(changes.records[idx].record)) {
                if (eventsNegotiated(cid)) {
                    shares[cid].records.push_back({.change = idx, .withKeys = true});
                }
            }
        }
        std::vector<::morph::wire::InstanceTopic> topics;
        topics.reserve(changes.instances.size());
        for (auto& change : changes.instances) {
            addInstanceTopic(std::move(change), topics, shares);
        }
        Authentications authentications;
        // Recipients sent the same topics share one merged body and its one encoded event; a recipient sent other
        // topics, or a record without its keys, has a body of its own.
        std::map<FanOutShare, std::shared_ptr<detail::SharedChanges>> bodies;
        std::size_t recipients = 0;
        for (auto& [cid, share] : shares) {
            bool const dropped =
                reauthorise(cid, share, changes.records, topics, caller, callerPrincipal, authentications, audience);
            if (!share.records.empty() || !share.instances.empty()) {
                auto [body, fresh] = bodies.try_emplace(std::move(share));
                if (fresh) {
                    body->second = sharedBody(body->first, changes.records, topics);
                }
                queueChanges(cid, body->second);
                ++recipients;
            }
            if (dropped) {
                // What was queued before the drop goes first, so the resync is
                // the last word on everything the connection watched.
                flushChanges(cid);
                sendResync(cid);
            }
        }
        ::morph::observe::detail::emitMetric(::morph::observe::Metric::fanOutRecipients,
                                             static_cast<double>(recipients));
    }

public:
    /// @brief The server strand, as an executor.
    ///
    /// What `runningOn(server.strand())` asks about: true inside every task the
    /// server runs on its own state, false elsewhere. A task posted to it runs
    /// in order with the server's own, never beside one.
    /// @return The strand every envelope, verb and `execute` admission runs on.
    [[nodiscard]] ::morph::exec::IExecutor& strand() noexcept { return _strand; }

    /// @brief Returns the configured payload-completeness rule.
    /// @return `ServerConfig::payloadCompleteness`, as given at construction.
    [[nodiscard]] PayloadCompleteness payloadCompleteness() const noexcept { return _config.payloadCompleteness; }

    /// @brief The server's health, answered on the server strand.
    ///
    /// Posted, so the answer reflects every envelope and verb this thread
    /// handed the server before calling. Callable from any thread; the caller
    /// attaches to the answer on @p replyExec, the owner it names.
    /// @param replyExec Executor the answer is delivered on, and the one the
    ///        caller attaches its callbacks from. Borrowed: it must outlive the
    ///        returned `Completion`'s delivery.
    /// @return A `Completion` settled on the server strand with `ready`, the
    ///         live model count and the in-flight execute count; its callbacks
    ///         run on @p replyExec.
    [[nodiscard]] ::morph::async::Completion<HealthStatus> health(::morph::exec::IExecutor& replyExec) {
        auto settleable = ::morph::async::Completion<HealthStatus>::makeSettleable(&replyExec);
        _strand.postTask([self = shared_from_this(), promise = std::move(settleable.second)]() mutable {
            self->noteOwner("RemoteServer::health");
            promise.resolve(self->snapshotHealth());
        });
        return std::move(settleable.first);
    }

    /// @brief Enters shutdown: from now on, `register`, `attach` and `execute`
    ///        envelopes are rejected with `err "server shutting down"`.
    ///        `deregister` is still served so clients can tear down cleanly.
    ///        `attach` is refused too, so a client cannot re-attach to a shared
    ///        instance during the drain window.
    ///
    /// Posted to the server strand: an envelope this thread hands `handle()`
    /// after this call returns is refused. Idempotent. There is no way back: a
    /// restarted service constructs a fresh `RemoteServer`.
    ///
    /// Also flips `health()`'s `ready` to `false` and calls
    /// `ServerConfig::healthHandler`, if set, with the post-shutdown status, on
    /// the server strand — what lets an orchestrator stop routing to this
    /// server while `drainedWithin()`'s drain runs.
    ///
    /// No step of a job starts once this returns. The steps that run may finish; one of a repeatable action is asked
    /// to stop after `JobsConfig::shutdownGrace`.
    void beginShutdown() {
        if (_jobs) {
            _jobHost->close();
            _jobs->beginShutdown();
        }
        _strand.postTask([self = shared_from_this()] {
            self->noteOwner("RemoteServer::beginShutdown");
            bool const wasReady = self->_ready;
            self->_shuttingDown = true;
            self->_ready = false;
            if (wasReady && self->_config.healthHandler) {
                self->_config.healthHandler(self->snapshotHealth());
            }
        });
    }

    /// @brief Answers whether every in-flight `execute` delivers its reply
    ///        within @p deadline.
    ///
    /// "In-flight" is one count, kept on the server strand: incremented when an
    /// `execute` is admitted for dispatch and decremented, on the strand, when
    /// its reply is sent — on every resolving path (`ok`, `err`, or a
    /// `LimitPolicy::executeTimeout` firing first). The same count
    /// `LimitPolicy::maxInFlightExecutes` gates and `health()`'s `inFlight`
    /// reads. Independent of `beginShutdown()`: it observes, it does not stop
    /// new work from arriving. A step of a job counts too, until its outcome is
    /// stored. Callable from any thread; nothing blocks. The
    /// caller attaches to the answer on @p replyExec, the owner it names.
    /// @param deadline Longest time to wait; `0` answers from the count as it
    ///        stands.
    /// @param replyExec Executor the answer is delivered on, and the one the
    ///        caller attaches its callbacks from. Borrowed: it must outlive the
    ///        returned `Completion`'s delivery.
    /// @return A `Completion` settled on the server strand: `true` once the
    ///         count is zero, `false` if @p deadline elapses first. Its
    ///         callbacks run on @p replyExec.
    [[nodiscard]] ::morph::async::Completion<bool> drainedWithin(std::chrono::milliseconds deadline,
                                                                 ::morph::exec::IExecutor& replyExec) {
        auto settleable = ::morph::async::Completion<bool>::makeSettleable(&replyExec);
        _strand.postTask(
            [self = shared_from_this(), deadline,
             promise = std::make_shared<::morph::async::Completion<bool>::Promise>(std::move(settleable.second))] {
                self->noteOwner("RemoteServer::drainedWithin");
                self->addDrainWaiter(deadline, promise);
            });
        return std::move(settleable.first);
    }

    /// @brief Looks for jobs to run now, instead of at the next poll: for a host that has just committed a job's row.
    ///
    /// The first call also starts the server's jobs, since no step may run before the server is held by a
    /// `std::shared_ptr`. morph's transports make it when they begin to listen, and so does the first envelope given
    /// to `handle()`; a host with a transport of its own calls it once the server is ready. Callable from any thread.
    /// Does nothing without `ServerConfig::jobs`.
    void wakeJobs() {
        if (_jobs) {
            _jobHost->bind(weak_from_this());
            _jobs->wake();
        }
    }

    /// @brief The server's jobs, for the host's own code.
    /// @return A handle that checks no rights; it holds the server weakly.
    [[nodiscard]] ::morph::jobs::JobsControl jobs() const { return ::morph::jobs::JobsControl{_jobs}; }

    /// @brief Ends the server's timer threads: what a host calls before it drops the server and destroys the pool.
    ///
    /// Waits for a timer callback still running, drops every timer still pending, and arms none afterwards, so once
    /// this returns no thread outside the worker pool calls the pool's `post()` for this server. Without it, a task
    /// holding the server can be queued on the server strand behind a timer's post that is still in progress, and the
    /// pool can be destroyed under that post (see `docs/spec/core/backend.md`, "Lifetime & ownership").
    ///
    /// From then on no timer fires: an execute still running gets no `timeout` reply, a `drainedWithin()` deadline
    /// does not elapse, a coalescing window does not close, a reported instant is not rechecked, and a procedure's
    /// wait for a gate or between two attempts ends only by its gate or its stop. No step of a job starts either.
    /// Everything else
    /// the server does is unchanged. Idempotent; callable from any thread.
    void stopTimers() {
        if (_jobs) {
            _jobHost->close();
            _jobs->stopTimers();
        }
        ::morph::async::detail::TimeoutScheduler* held = nullptr;
        {
            std::scoped_lock const lock{_timerMutex};
            _timersStopped = true;
            held = _strandTimer.get();
        }
        // Outside the lock, so the server strand arming a timer never waits for a running callback.
        if (_executeTimeouts) {
            _executeTimeouts->stop();
        }
        if (held != nullptr) {
            held->stop();
        }
        _procedureTimeouts->stop();
    }

private:
    /// A settleable `bool` completion, held by a drain waiter.
    using DrainPromise = std::shared_ptr<::morph::async::Completion<bool>::Promise>;

    /// An envelope decoded on the transport's thread, or why it could not be.
    struct Decoded {
        std::optional<::morph::wire::Envelope> env;
        /// The raw message, kept only when the decode failed, for the log line.
        std::string raw;
        /// The decode exception's message, when the decode failed.
        std::string error;
    };

    /// One connection's writer, and whether `post` has held an event back
    /// from it since the last drain.
    struct ConnectionOutbox {
        ConnectionWriter writer;
        bool owesResync{false};
        // The changes merged for the connection's next `changes` event.
        detail::ChangeCoalescer queued;
        // The armed coalescing window, `0` when none is: the timer's handle,
        // and the number the flush it posts must match to send the queue.
        ::morph::async::detail::TimeoutScheduler::Handle windowTimer{0};
        std::uint64_t window{0};
    };

    /// One record change a fan-out sends a recipient: its index in the
    /// fan-out's changes, and whether its keys are sent.
    struct FanOutRecord {
        std::size_t change{0};
        bool withKeys{true};
        auto operator<=>(FanOutRecord const&) const = default;
    };

    /// What one fan-out sends one recipient, as indices into the fan-out's
    /// record changes and instance topics: a change is read where it is, not
    /// copied for each recipient. Two equal shares are sent the same body.
    struct FanOutShare {
        std::vector<FanOutRecord> records;
        std::vector<std::size_t> instances;
        auto operator<=>(FanOutShare const&) const = default;
    };

    /// @brief Rejects a configuration whose protocol range is empty.
    /// @param config The configuration to check.
    /// @return @p config, unchanged.
    /// @throws std::invalid_argument if `minProtocolVersion > maxProtocolVersion`.
    static ServerConfig validated(ServerConfig config) {
        if (config.minProtocolVersion > config.maxProtocolVersion) {
            throw std::invalid_argument("ServerConfig: minProtocolVersion must not exceed maxProtocolVersion");
        }
        if (config.coalesceWindow.count() < 0) {
            throw std::invalid_argument("ServerConfig: coalesceWindow must not be negative");
        }
        if (config.clockRecheck.count() <= 0) {
            throw std::invalid_argument("ServerConfig: clockRecheck must be positive");
        }
        if (std::ranges::find(config.services, nullptr) != config.services.end()) {
            throw std::invalid_argument("ServerConfig: services must not hold a null entry");
        }
        config.procedures.validate();
        if (config.jobs) {
            config.jobs->validate();
        }
        return config;
    }

    /// One reporter of a time-derived fact, and what the server knows of it. Server strand state.
    struct TimeFact {
        ::morph::effects::ChangeTimeSource source;
        /// The instant the model last reported; empty while none is pending or an ask is in flight.
        std::optional<::morph::time::DateTime> next;
        /// The instant that was waited for when the ask in flight began; it still fires if it passes meanwhile.
        std::optional<::morph::time::DateTime> waited;
        /// The instant most recently fanned out; a report at or before it that the server's clock has also passed is
        /// the model's own clock running behind the server's, and is ignored, so one instant never fires twice.
        std::optional<::morph::time::DateTime> fired;
        /// An ask is running on a model strand.
        bool asking{false};
        /// A change arrived while an ask ran, whose answer may predate it.
        bool askAgain{false};
        /// The timer armed for `next`, and the number its wake-up carries.
        ::morph::async::detail::TimeoutScheduler::Handle timer{0};
        std::uint64_t wake{0};
    };

    /// @brief The server's "now".
    /// @return `ServerConfig::clock`, or the system clock when none is configured.
    [[nodiscard]] ::morph::time::DateTime now() const {
        return _config.clock ? _config.clock() : ::morph::time::DateTime::now();
    }

    /// @brief Begins asking every reporter this server can run for its instant, once, on the first envelope the
    /// server handles.
    ///
    /// Not in the constructor: asking runs model code, and a task needs the server held by a `shared_ptr`. A reporter
    /// whose model this server's registry does not hold is skipped: the declarations are process-wide, the registry is
    /// this server's, and an ask it cannot answer would only be a model-strand task outliving whoever owns it.
    /// On the server strand.
    void startTimeFacts() {
        if (_timeFactsStarted) {
            return;
        }
        _timeFactsStarted = true;
        for (auto const& source : ::morph::effects::detail::resolved().changeTimes) {
            if (_registry.contains(source.model)) {
                _timeFacts.push_back(TimeFact{.source = source});
            }
        }
        for (std::size_t index = 0; index < _timeFacts.size(); ++index) {
            askTimeFact(index);
        }
    }

    /// @brief Asks again every reporter that names a record @p changes holds: its next instant may have moved.
    /// @param changes What is about to be fanned out. On the server strand.
    void askTimeFactsNamedIn(::morph::effects::Changes const& changes) {
        for (std::size_t index = 0; index < _timeFacts.size(); ++index) {
            auto const& named = _timeFacts.at(index).source.records;
            bool const touched =
                std::ranges::any_of(changes.records, [&](::morph::effects::RecordChange const& change) {
                    return std::ranges::find(named, change.record) != named.end();
                });
            if (touched) {
                askTimeFact(index);
            }
        }
    }

    /// @brief Posts @p work to the server strand from a timer callback (`_strandTimer`'s or `_executeTimeouts`'),
    ///        without taking a reference to the server on the timer thread.
    ///
    /// A reference taken there would keep the server past a host's drop of its own while the timer thread still posts
    /// to the pool. Without one, `this` stays valid while a callback runs, because `stopTimers()` and `~RemoteServer`
    /// both wait for a running callback. The post itself may still be in progress when the host drops the server;
    /// `stopTimers()`, which a host calls first, is what waits for it. The task takes the server when it runs; one
    /// still queued when the server goes is dropped by the strand's close.
    /// @tparam Work Callable `void(RemoteServer&)`, run on the server strand.
    /// @param weak The server, held weakly.
    /// @param work What to run.
    template <typename Work>
    void postFromTimer(std::weak_ptr<RemoteServer> weak, Work work) {
        _strand.postTask([weak = std::move(weak), work = std::move(work)]() mutable {
            if (auto const self = weak.lock()) {
                work(*self);
            }
        });
    }

    /// @brief The scheduler for drain deadlines, coalescing windows and clock rechecks, made by the first that needs
    ///        one; a stopped one once `stopTimers()` has run, so nothing it is given fires.
    ///
    /// Made under `_timerMutex`, which `stopTimers()` reads it under from another thread. On the server strand.
    /// @return It.
    [[nodiscard]] ::morph::async::detail::TimeoutScheduler& strandTimer() {
        std::scoped_lock const lock{_timerMutex};
        if (!_strandTimer) {
            _strandTimer = std::make_unique<::morph::async::detail::TimeoutScheduler>();
            if (_timersStopped) {
                _strandTimer->stop();
            }
        }
        return *_strandTimer;
    }

    // The log categories the server writes, listed in docs/spec/core/logger.md.
    /// Records about an envelope as it is decoded and dispatched.
    static constexpr std::string_view kLogDispatch = "remote.dispatch";
    /// The full text of an error a reply redacts.
    static constexpr std::string_view kLogError = "remote.error";
    /// Failures while fanning a call's changes out.
    static constexpr std::string_view kLogFanOut = "remote.fanOut";

    /// @brief The log fields of a record about the call @p env carries.
    /// @param category The record's category.
    /// @param env      The call's envelope; the fields view it.
    /// @return Its request id, model type and action type under @p category.
    [[nodiscard]] static ::morph::log::LogFields callFields(std::string_view category,
                                                            ::morph::wire::Envelope const& env) noexcept {
        return {.category = category,
                .requestId = env.session.requestId,
                .modelType = env.modelType,
                .actionType = env.actionType};
    }

    /// @brief The `err` envelope that answers @p callId for @p error.
    ///
    /// An `ActionRefusal` carries its code and arguments, and the framework's own errors about the request keep
    /// their text. Any other exception is redacted (`redactedText`); one that is not a `std::exception` answers
    /// `unknown exception`. Callable from the server strand and from model strands.
    /// @param error  What was thrown; never null.
    /// @param callId The call the reply answers.
    /// @param fields The failed call's, for the record a redacted error is logged under.
    /// @return The reply envelope.
    [[nodiscard]] ::morph::wire::Envelope failureReply(std::exception_ptr const& error, std::uint64_t callId,
                                                       ::morph::log::LogFields const& fields) {
        try {
            std::rethrow_exception(error);
        } catch (::morph::model::ActionRefusal const& refusal) {
            // The code and arguments travel beside the message, so the client words the refusal itself.
            return ::morph::wire::makeRefusalErr(refusal, callId);
        } catch (::morph::model::detail::RequestError const& exc) {
            return ::morph::wire::makeErr(exc.what(), callId);
        } catch (::morph::model::detail::ParseError const& exc) {
            return ::morph::wire::makeErr(exc.what(), callId);
        } catch (::morph::model::ValidationError const& exc) {
            return ::morph::wire::makeErr(exc.what(), callId);
        } catch (::morph::forms::QuantityDecodeError const& exc) {
            // The framework's own check of what the client sent; its text names the field alone.
            return ::morph::wire::makeErr(exc.what(), callId);
        } catch (std::exception const& exc) {
            return ::morph::wire::makeErr(redactedText(exc, fields), callId);
        } catch (...) {
            return ::morph::wire::makeErr("unknown exception", callId);
        }
    }

    /// @brief The text sent to the client for @p error, an exception the framework did not raise itself.
    ///
    /// Logs the full text under a fresh reference first, so the reference a client reports finds it. Then asks
    /// `ServerConfig::errorText`, and falls back to the default text when there is none or it throws.
    /// @param error  The exception.
    /// @param fields The failed call's, for the records logged here.
    /// @return The text, which never holds `error.what()` unless the host's `errorText` put it there.
    [[nodiscard]] std::string redactedText(std::exception const& error, ::morph::log::LogFields const& fields) {
        std::string const reference =
            std::format("{:016x}", _errorReferences.permute(_errorCount.fetch_add(1, std::memory_order_relaxed) + 1));
        ::morph::log::logError(fields, "[RemoteServer] error reference {}: {}", reference, error.what());
        if (_config.errorText) {
            try {
                return _config.errorText(error, reference);
            } catch (std::exception const& thrown) {
                ::morph::log::logError(fields, "[RemoteServer] errorText threw for reference {}: {}", reference,
                                       thrown.what());
            } catch (...) {
                ::morph::log::logError(fields, "[RemoteServer] errorText threw for reference {}", reference);
            }
        }
        // An action that ran but whose journal append failed must not read as one that did not run: a retry would
        // run it twice.
        bool const unrecorded = dynamic_cast<::morph::model::ActionRecordingError const*>(&error) != nullptr;
        return std::format("{} (reference {})", unrecorded ? "action executed but was not recorded" : "internal error",
                           reference);
    }

    /// @brief Runs reporter @p index on a fresh instance of its model and takes its answer back to the strand.
    ///
    /// One ask runs at a time; a request made during one is remembered and asks once more when it ends. The ask
    /// runs on a model strand, never the server's, so a model that reads a database does not hold up the server.
    /// @param index The reporter's place in `_timeFacts`. On the server strand.
    void askTimeFact(std::size_t index) {
        TimeFact& fact = _timeFacts.at(index);
        if (fact.asking) {
            fact.askAgain = true;
            return;
        }
        fact.asking = true;
        fact.waited = std::exchange(fact.next, std::nullopt);
        _strands->post(nextOpaqueId(), [self = shared_from_this(), index, source = fact.source] {
            std::optional<::morph::time::DateTime> reported;
            try {
                auto holder = self->_registry.create(source.model);
                std::string const result = self->_dispatcher.dispatch(source.model, source.action, *holder, "{}");
                if (auto const error = glz::read_json(reported, result)) {
                    reported.reset();
                    ::morph::log::logError("[timeFacts] {} answered {}: not an instant", source.action, result);
                }
            } catch (const std::exception& exc) {
                ::morph::log::logError("[timeFacts] {} not answered: {}", source.action, exc.what());
            } catch (...) {
                ::morph::log::logError("[timeFacts] {} not answered: unknown exception", source.action);
            }
            self->_strand.postTask([self, index, reported] { self->timeFactAnswered(index, reported); });
        });
    }

    /// @brief Takes reporter @p index's answer and waits for its instant.
    /// @param index The reporter's place in `_timeFacts`.
    /// @param reported The instant, or empty when none is pending or the ask failed. On the server strand.
    void timeFactAnswered(std::size_t index, std::optional<::morph::time::DateTime> reported) {
        noteOwner("RemoteServer::timeFactAnswered");
        TimeFact& fact = _timeFacts.at(index);
        fact.asking = false;
        auto const waited = std::exchange(fact.waited, std::nullopt);
        if (waited && (!reported || *waited < *reported) && *waited <= now()) {
            // The instant came while the model was being asked, and the model, whose answer lies after its own now,
            // no longer names it. Its fan-out asks for the following one.
            fact.askAgain = false;
            fact.next = waited;
            fireTimeFact(index);
            return;
        }
        // Only one the clock has passed too: after the clock is set back, a fired instant comes a second time.
        if (reported && fact.fired && *reported <= *fact.fired && *reported <= now()) {
            ::morph::log::logWarn("[timeFacts] {} reported an instant it already reported; ignored",
                                  fact.source.action);
            reported.reset();
        }
        fact.next = reported;
        if (fact.askAgain) {
            fact.askAgain = false;
            askTimeFact(index);
            return;
        }
        waitForTimeFact(index);
    }

    /// @brief Sleeps until reporter @p index's instant, or `clockRecheck`, whichever is sooner, then reads the clock.
    /// @param index The reporter's place in `_timeFacts`. On the server strand.
    void waitForTimeFact(std::size_t index) {
        TimeFact& fact = _timeFacts.at(index);
        if (fact.timer != 0 && _strandTimer) {
            _strandTimer->cancel(fact.timer);
        }
        fact.timer = 0;
        if (!fact.next || fact.asking) {
            return;
        }
        auto const remaining = std::chrono::duration_cast<std::chrono::milliseconds>(fact.next->value - now().value);
        if (remaining.count() <= 0) {
            fireTimeFact(index);
            return;
        }
        std::uint64_t const wake = ++fact.wake;
        try {
            fact.timer = strandTimer().schedule(
                std::min(remaining, _config.clockRecheck), [this, weak = weak_from_this(), index, wake] {
                    postFromTimer(weak, [index, wake](RemoteServer& self) { self.timeFactWoke(index, wake); });
                });
        } catch (const std::exception& exc) {
            // The first timer makes a thread and its loop, which a process out of either cannot. The instant stays,
            // and the next change that names the reporter's records waits for it again.
            ::morph::log::logError("[timeFacts] {}'s instant is not waited for: {}", fact.source.action, exc.what());
        }
    }

    /// @brief Reads the clock after a sleep, and fires the instant if it has come, or waits on.
    /// @param index The reporter's place in `_timeFacts`.
    /// @param wake The number the wait carried; a later wait has superseded a different one.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a place, then a number; swapped, nothing matches and the wake is dropped.
    void timeFactWoke(std::size_t index, std::uint64_t wake) {
        noteOwner("RemoteServer::timeFactWoke");
        if (_timeFacts.at(index).wake != wake) {
            return;
        }
        _timeFacts.at(index).timer = 0;
        waitForTimeFact(index);
    }

    /// @brief Fans out the change reporter @p index's instant makes, through the path an action's effects take.
    ///
    /// The instant is consumed first. The fan-out names the reporter's records, so it asks for the following
    /// instant by itself.
    /// @param index The reporter's place in `_timeFacts`. On the server strand.
    void fireTimeFact(std::size_t index) {
        TimeFact& fact = _timeFacts.at(index);
        fact.fired = fact.next;
        fact.next.reset();
        auto changes =
            ::morph::effects::detail::wholeTypeChanges(::morph::effects::detail::resolved(), fact.source.records);
        fanOut(std::move(changes), 0, std::string_view{});
    }

    /// @brief Hands each service this server, the first time any of them is about to answer. On the server strand.
    void bindServices() {
        if (_servicesBound) {
            return;
        }
        _servicesBound = true;
        for (const auto& service : _config.services) {
            // One service's failure must not leave the ones after it without their server.
            try {
                service->bound(weak_from_this());
            } catch (const std::exception& exc) {
                ::morph::log::logError("[service] a service did not take its server: {}", exc.what());
            } catch (...) {
                ::morph::log::logError("[service] a service did not take its server");
            }
        }
    }

    /// @brief Tells each service that @p cid closed. On the server strand.
    /// @param cid The connection.
    void notifyServicesClosed(ConnectionId cid) {
        for (const auto& service : _config.services) {
            try {
                service->connectionClosed(cid);
            } catch (const std::exception& exc) {
                ::morph::log::logError("[service] a connection's close was not handled: {}", exc.what());
            } catch (...) {
                ::morph::log::logError("[service] a connection's close was not handled");
            }
        }
    }

    /// @brief The service that answers @p kind, if any.
    /// @param kind The envelope's `kind`.
    /// @return The first configured service that serves it, or null.
    [[nodiscard]] IEnvelopeService* serviceFor(std::string_view kind) const {
        for (const auto& service : _config.services) {
            if (service->serves(kind)) {
                return service.get();
            }
        }
        return nullptr;
    }

    /// @brief Decodes @p msg, keeping the message and the error when it fails.
    /// @param msg JSON-encoded envelope.
    /// @return The envelope, or the raw message and the decode error.
    static Decoded decodeEnvelope(std::string msg) {
        Decoded decoded;
        try {
            decoded.env = ::morph::wire::decode(msg);
        } catch (const std::exception& exc) {
            decoded.raw = std::move(msg);
            decoded.error = exc.what();
        }
        return decoded;
    }

    /// @brief Shared body of both `handle()` overloads: one decode here, on the
    ///        transport's thread, and one post to the server strand.
    /// @param msg   JSON-encoded `morph::wire::Envelope` (via `wire::encode`).
    /// @param reply Callback invoked with the JSON-encoded reply envelope.
    /// @param cid   Connection scope; `0` means unscoped (see `handle()`'s own doc).
    void handleImpl(std::string msg, std::function<void(std::string)> reply, ConnectionId cid) {
        _strand.postTask([self = shared_from_this(), decoded = decodeEnvelope(std::move(msg)),
                          reply = std::move(reply),
                          cid]() mutable { self->dispatchDecoded(std::move(decoded), reply, cid); });
    }

    /// @brief Records that the calling body touches server-strand state; a
    ///        debug build asserts it runs on the server strand.
    /// @param site Static name of the body.
    void noteOwner(char const* site) {
        ::morph::exec::detail::noteOwner(site, _strand.coreExecutor(), _strand.runningHere());
    }

    /// @brief The health snapshot. On the server strand.
    /// @return `ready`, the live instance count, the in-flight count.
    [[nodiscard]] HealthStatus snapshotHealth() const {
        return HealthStatus{.ready = _ready, .liveModels = _instances.size(), .inFlight = _inFlight};
    }

    /// @brief Body of `closeConnection`. On the server strand.
    /// @param cid Connection scope to close.
    void closeConnectionHere(ConnectionId cid) {
        MORPH_ZONE("RemoteServer::closeConnection");
        noteOwner("RemoteServer::closeConnection");
        discardChanges(cid);
        _writers.erase(cid);
        _facts.erase(cid);
        _rawBodies.erase(cid);
        _refusedReleases.erase(cid);
        _watches.dropConnection(cid);
        _principalBaselines.erase(cid);
        auto scopeIter = _connectionScopes.find(cid);
        if (scopeIter == _connectionScopes.end()) {
            return;
        }
        for (const auto& [mid, refs] : scopeIter->second) {
            // Release exactly as many references as this connection held. A
            // shared instance another connection is still attached to survives;
            // a private one (count 1, no directory entry) is erased outright.
            for (std::size_t idx = 0; idx < refs; ++idx) {
                releaseInstance(mid);
            }
        }
        _connectionScopes.erase(scopeIter);
        notifyServicesClosed(cid);
    }

    /// @brief Judges the release a `"hello"` states, and remembers a refused one for its connection. On the server
    ///        strand.
    /// @param hello The `"hello"` request.
    /// @param cid   Connection it arrived on.
    /// @return Nothing when the client is accepted, else the refusal.
    std::optional<::morph::model::ActionRefusal> judgeRelease(const ::morph::wire::Envelope& hello, ConnectionId cid) {
        if (!_config.release) {
            return std::nullopt;
        }
        auto refused = _config.release->accepts.check(::morph::wire::helloClient(hello), _config.release->own);
        _refusedReleases.erase(cid);
        if (refused) {
            ::morph::log::logInfo("[RemoteServer] connection {}: {}", cid, refused->what());
            if (cid != 0 && _connectionScopes.contains(cid)) {
                _refusedReleases.emplace(cid, *refused);
            }
        }
        return refused;
    }

    /// @brief Settles the body form connection @p cid takes once its `"hello"`
    ///        @p hello is answered, and tells its writer whether the peer
    ///        reads binary frames. On the server strand.
    ///
    /// Raw only when this server offers `rawBody` and @p hello offered it too,
    /// and only for an open connection: an unscoped message has no connection
    /// to keep a form for. Binary likewise for `binaryFrames`, told to a
    /// writer that has a `binaryFrames` callable. A later `"hello"` on the
    /// connection settles both again.
    /// @param hello The `"hello"` request just answered.
    /// @param cid   Connection it arrived on.
    void settleBodyForm(const ::morph::wire::Envelope& hello, ConnectionId cid) {
        if (cid == 0 || !_connectionScopes.contains(cid)) {
            return;
        }
        if (_config.rawBody && ::morph::wire::helloOffers(hello, ::morph::wire::kCapabilityRawBody)) {
            _rawBodies.insert(cid);
        } else {
            _rawBodies.erase(cid);
        }
        // After the reply was handed over, so the reply itself goes out as a
        // text frame and the peer reads it before anything binary.
        if (auto found = _writers.find(cid); found != _writers.end() && found->second.writer.binaryFrames) {
            bool const binary =
                _config.binaryFrames && ::morph::wire::helloOffers(hello, ::morph::wire::kCapabilityBinaryFrames);
            try {
                found->second.writer.binaryFrames(binary);
            } catch (const std::exception& exc) {
                ::morph::log::logWarn("[RemoteServer] connection {}: binaryFrames threw: {}", cid, exc.what());
            } catch (...) {
                ::morph::log::logWarn("[RemoteServer] connection {}: binaryFrames threw", cid);
            }
        }
    }

    /// @brief The form the server writes bodies in to connection @p cid. On the
    ///        server strand.
    /// @param cid Connection; `0` and any unknown one take the escaped form.
    /// @return `Raw` once the connection's `"hello"` exchange settled it, else `Escaped`.
    [[nodiscard]] ::morph::wire::BodyForm bodyFormOf(ConnectionId cid) const {
        return _rawBodies.contains(cid) ? ::morph::wire::BodyForm::Raw : ::morph::wire::BodyForm::Escaped;
    }

    /// @brief The facts a service records for connection @p cid. On the server
    ///        strand.
    ///
    /// Fresh facts for `0`, an unknown `cid` or one already closed, so what a
    /// service sets there outlives no reply: a fact is kept only where the
    /// connection that negotiated it can be found again. Only an open
    /// connection's own facts name it; the throwaway ones carry `cid` 0, so a
    /// service treats a request on a closed connection as one with no
    /// connection and opens nothing that its close would have ended.
    /// @param cid Connection the envelope arrived on.
    /// @return The connection's facts, or throwaway ones.
    [[nodiscard]] ConnectionFacts& factsOf(ConnectionId cid) {
        if (cid == 0 || !_connectionScopes.contains(cid)) {
            _throwawayFacts = ConnectionFacts{};
            return _throwawayFacts;
        }
        ConnectionFacts& facts = _facts[cid];
        facts.cid = cid;
        return facts;
    }

    /// @brief Whether @p envelope exceeds `wire::kMaxEnvelopeBytes`; such an
    ///        envelope is counted as `Metric::eventOversize`, logged, and not sent.
    /// @param cid      Connection it was meant for.
    /// @param envelope The encoded envelope.
    /// @return `true` when it must be dropped.
    static bool oversized(ConnectionId cid, std::string const& envelope) {
        if (envelope.size() <= ::morph::wire::kMaxEnvelopeBytes) {
            return false;
        }
        ::morph::observe::detail::emitMetric(::morph::observe::Metric::eventOversize, 1.0);
        ::morph::log::logWarn("[post] envelope for connection {} dropped: {} bytes exceeds {}", cid, envelope.size(),
                              ::morph::wire::kMaxEnvelopeBytes);
        return true;
    }

    /// @brief The connections whose scope holds @p mid. On the server strand.
    ///
    /// A private instance is held by the connection that registered it; every
    /// holder is named, so routing does not depend on which connection ran
    /// the action.
    /// @param mid Instance.
    /// @return The connections, ascending.
    [[nodiscard]] std::vector<ConnectionId> scopesHolding(::morph::exec::detail::ModelId mid) const {
        std::vector<ConnectionId> holders;
        for (auto const& [cid, scope] : _connectionScopes) {
            if (scope.contains(mid)) {
                holders.push_back(cid);
            }
        }
        return holders;
    }

    /// One fan-out's `authenticate` answers, by (stored principal, token):
    /// whether the token still verifies as the principal it was admitted for.
    using Authentications = std::map<std::pair<std::string, std::string>, bool>;

    /// @brief Whether @p watch's session still authenticates as the principal
    ///        it was admitted for. On the server strand.
    ///
    /// An expired or revoked token verifies as no principal, which differs
    /// from a non-empty stored one. A watch admitted with no verified
    /// principal, as under an authorizer that never authenticates, was not
    /// admitted on authentication and still passes. Asked once per session
    /// per fan-out.
    /// @param watch What the watch was admitted on.
    /// @param asked This fan-out's answers so far; extended in place.
    /// @return True when the session still verifies as `watch.principal`.
    [[nodiscard]] bool stillAuthenticated(detail::Watch const& watch, Authentications& asked) const {
        auto [found, fresh] = asked.try_emplace({watch.principal, watch.context.token}, false);
        if (fresh) {
            found->second = verifiedPrincipal(watch.context) == watch.principal;
        }
        return found->second;
    }

    /// @brief Adds one changed instance's topic to the body of every connection
    ///        it reaches, for `fanOut`. On the server strand.
    ///
    /// An instance is matched by the directory key it holds now; a private one
    /// reaches the scopes that hold it.
    /// @param change The changed instance.
    /// @param topics The fan-out's instance topics; the change's is appended.
    /// @param shares Each recipient's share of the fan-out; extended in place.
    void addInstanceTopic(::morph::effects::InstanceChange change, std::vector<::morph::wire::InstanceTopic>& topics,
                          std::map<ConnectionId, FanOutShare>& shares) {
        ::morph::exec::detail::ModelId const mid{change.instance};
        if (change.primary.empty()) {
            // Keyed after admission: the topic is the key it holds now.
            if (auto const* inst = _instances.find(mid); inst != nullptr && inst->sharedKey) {
                change.primary = inst->sharedKey->second;
            }
        }
        auto const recipients =
            change.primary.empty() ? scopesHolding(mid) : _watches.watchersOf(change.modelType, change.primary);
        std::size_t const idx = topics.size();
        topics.push_back(::morph::wire::InstanceTopic{.modelType = std::move(change.modelType),
                                                      .primary = std::move(change.primary),
                                                      .instance = change.instance});
        for (ConnectionId const cid : recipients) {
            if (eventsNegotiated(cid)) {
                shares[cid].instances.push_back(idx);
            }
        }
    }

    /// @brief Narrows @p share to the topics connection @p cid may still be
    ///        sent, re-authorising each watch by the rule that admitted it.
    ///        On the server strand.
    ///
    /// For each watched topic, in order: the watch's stored session must
    /// still authenticate (`stillAuthenticated`), or every watch @p cid holds
    /// under that session is dropped; then the topic's admission rule is run
    /// again on that session, `mayWatchRecord` or `mayWatchInstance`, with
    /// the answers they cache per principal and token, or that one watch is
    /// dropped. A dropped watch's topic leaves @p share. Which action wrote
    /// the change is not checked: a principal that may list a record but not
    /// write it still receives its changes. The caller owes the connection a
    /// `resync` when this drops anything; the client answers it by sending
    /// its whole watch set again, which is admitted afresh.
    ///
    /// A private instance's topic has no watch: it is sent to the scope that
    /// holds the instance, and kept.
    ///
    /// A record registered with `morph::record::privateKeys` is sent without its keys unless its watch's principal is
    /// @p callerPrincipal, or, where neither was verified, @p cid is @p caller: keys name rows the writer's principal
    /// may see, and a principal that filters rows differently must not learn them. Without keys, the recipient
    /// refetches every entry holding the record.
    /// @param cid             Recipient.
    /// @param share           The topics `fanOut` chose for it; narrowed in place.
    /// @param records         The fan-out's record changes, which @p share indexes.
    /// @param topics          The fan-out's instance topics, which @p share indexes.
    /// @param caller          Connection the execute arrived on; `0` for unscoped.
    /// @param callerPrincipal The execute's verified principal; empty when none was.
    /// @param asked           This fan-out's `authenticate` answers; extended in place.
    /// @param audience        Whom the records are told to; the watch of one left out stays.
    /// @return True when any of @p cid's watches was dropped.
    // NOLINTNEXTLINE(readability-function-cognitive-complexity): one check per kind of attachment a new principal may lose
    [[nodiscard]] bool reauthorise(ConnectionId cid, FanOutShare& share,
                                   std::vector<::morph::effects::RecordChange> const& records,
                                   std::vector<::morph::wire::InstanceTopic> const& topics, ConnectionId caller,
                                   std::string_view callerPrincipal, Authentications& asked,
                                   Audience const& audience) {
        bool dropped = false;
        // The authorizer is host code and may throw, for a token it cannot check: that is a failed check for this
        // watch alone, so the connections after this one still get the change.
        auto const passes = [](auto&& check) {
            try {
                return static_cast<bool>(check());
            } catch (std::exception const& exc) {
                ::morph::log::logError(::morph::log::LogFields{.category = kLogFanOut},
                                       "[fanOut] a watch's check threw and counts as failed: {}", exc.what());
            } catch (...) {
                ::morph::log::logError(::morph::log::LogFields{.category = kLogFanOut},
                                       "[fanOut] a watch's check threw and counts as failed: unknown exception");
            }
            return false;
        };
        // Copied out before a drop: dropping frees the `Watch` it came from.
        auto const authenticated = [&](detail::Watch const& watch) {
            if (passes([&] { return stillAuthenticated(watch, asked); })) {
                return true;
            }
            std::string const principal = watch.principal;
            std::string const token = watch.context.token;
            _watches.dropSession(cid, principal, token);
            dropped = true;
            return false;
        };
        std::size_t keptRecords = 0;
        for (FanOutRecord pick : share.records) {
            auto const& change = records.at(pick.change);
            auto const* watch = _watches.watchOf(cid, change.record);
            if (watch == nullptr || !authenticated(*watch)) {
                continue;
            }
            if (!passes([&] { return mayWatchRecord(watch->context, change.record); })) {
                _watches.remove(cid, ::morph::wire::WatchBody{.records = {change.record}, .instances = {}});
                dropped = true;
                continue;
            }
            if (audience && !passes([&] { return audience(watch->context); })) {
                continue;
            }
            // A connection may have signed in as someone else since the call was admitted, so it stands for the
            // writer only while neither side has a verified principal to compare.
            bool const writer = callerPrincipal.empty() && watch->principal.empty()
                                    ? cid == caller
                                    : watch->principal == callerPrincipal;
            pick.withKeys = change.keys.has_value() && !keysHidden(change.record, writer);
            share.records.at(keptRecords++) = pick;
        }
        share.records.resize(keptRecords);
        std::size_t keptInstances = 0;
        for (std::size_t const idx : share.instances) {
            auto const& topic = topics.at(idx);
            if (!topic.primary.empty()) {
                auto const* watch = _watches.watchOf(cid, topic.modelType, topic.primary);
                if (watch == nullptr || !authenticated(*watch)) {
                    continue;
                }
                if (!passes([&] { return mayWatchInstance(watch->context, topic.modelType); })) {
                    _watches.remove(cid, ::morph::wire::WatchBody{
                                             .records = {},
                                             .instances = {{.modelType = topic.modelType, .primary = topic.primary}}});
                    dropped = true;
                    continue;
                }
            }
            share.instances.at(keptInstances++) = idx;
        }
        share.instances.resize(keptInstances);
        return dropped;
    }

    /// @brief Whether a change to @p record is sent without its keys: the
    ///        record is registered with `morph::record::privateKeys` and the
    ///        recipient is not the writer.
    /// @param record The changed record's wire name.
    /// @param writer True when the recipient is the execute's own connection, or
    ///        watches as the execute's verified principal.
    /// @return True when the recipient is sent the change as a whole-type one.
    [[nodiscard]] static bool keysHidden(std::string_view record, bool writer) {
        if (writer) {
            return false;
        }
        auto const* info = ::morph::effects::recordNamed(record);
        return info != nullptr && info->privateKeys;
    }

    /// @brief Sends @p cid one `resync` event, owed because the server dropped
    ///        some of its watches on its own. On the server strand.
    ///
    /// The client answers a `resync` by marking what it watches stale and
    /// sending its whole watch set again with `replace: true`; a topic still
    /// refused comes back in the `WatchReply`. Without it, a client whose
    /// watch was dropped would stop receiving that topic's changes and never
    /// know. Sent only to a connection that negotiated events, and through
    /// `postHere`, so a connection held back behind its backlog gets the one
    /// `resync` its drain already owes it. An `unwatch`, a `replace`, a close
    /// and a write failure drop watches without one: the first two are the
    /// client's own, and the last two leave no connection to tell.
    /// @param cid Connection whose watches were dropped.
    void sendResync(ConnectionId cid) {
        if (eventsNegotiated(cid)) {
            postHere(cid, ::morph::wire::encode(::morph::wire::makeEvent(::morph::wire::kResyncTopic, "{}")));
        }
    }

    /// @brief Queues @p body for connection @p cid's next `changes` event. On
    ///        the server strand.
    ///
    /// Sent at once when the queue reaches `detail::kCoalesceKeyLimit` or the
    /// window is zero; otherwise the first change queued opens the window,
    /// whose close posts `closeWindow` back to the strand. Dropped for a
    /// connection with no writer, and for one owed a `resync`, which tells it
    /// more than the changes would.
    /// @param cid  Recipient connection.
    /// @param body Its re-authorised share of one fan-out, merged; shared with
    ///        every recipient of the fan-out sent the same topics.
    void queueChanges(ConnectionId cid, std::shared_ptr<detail::SharedChanges> const& body) {
        auto found = _writers.find(cid);
        if (found == _writers.end() || found->second.owesResync) {
            return;
        }
        ConnectionOutbox& outbox = found->second;
        outbox.queued.add(body);
        if (_config.coalesceWindow.count() == 0 || outbox.queued.keyCount() >= detail::kCoalesceKeyLimit) {
            flushChanges(cid);
            return;
        }
        if (outbox.window != 0) {
            return;
        }
        std::uint64_t const window = ++_nextWindow;
        try {
            outbox.windowTimer =
                strandTimer().schedule(_config.coalesceWindow, [this, weak = weak_from_this(), cid, window] {
                    postFromTimer(weak, [cid, window](RemoteServer& self) { self.closeWindow(cid, window); });
                });
        } catch (std::exception const& error) {
            // The first timer makes a thread and its loop, which a process out of either cannot. A window no timer
            // closes would hold this change and every later one back.
            ::morph::log::logWarn("[remote] no timer for a connection's changes, so they are sent at once: {}",
                                  error.what());
            flushChanges(cid);
            return;
        }
        // The timer's callback only posts to this strand, so it reads the number after it is set.
        outbox.window = window;
    }

    /// @brief Sends connection @p cid's queue when its window @p window
    ///        closes. On the server strand.
    ///
    /// Nothing is sent when the queue was sent since (by the key limit or a
    /// `resync`) and a later window is open, or when the connection closed.
    /// @param cid    Connection whose window closed.
    /// @param window The number its `queueChanges` gave the window.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a connection, then its window's number; swapped, nothing matches and nothing is sent.
    void closeWindow(ConnectionId cid, std::uint64_t window) {
        noteOwner("RemoteServer::closeWindow");
        auto found = _writers.find(cid);
        if (found == _writers.end() || found->second.window != window) {
            return;
        }
        found->second.window = 0;
        found->second.windowTimer = 0;
        flushChanges(cid);
    }

    /// @brief Drops what connection @p cid has queued and closes its window,
    ///        sending nothing. On the server strand.
    /// @param cid Connection whose queue is discarded.
    /// @return `true` when something was queued.
    bool discardChanges(ConnectionId cid) {
        auto found = _writers.find(cid);
        if (found == _writers.end()) {
            return false;
        }
        ConnectionOutbox& outbox = found->second;
        if (outbox.windowTimer != 0) {
            _strandTimer->cancel(outbox.windowTimer);
        }
        outbox.window = 0;
        outbox.windowTimer = 0;
        bool const queued = !outbox.queued.empty();
        // A held share is released, not merged into a body that is dropped.
        (void)outbox.queued.takeShared();
        (void)outbox.queued.take();
        return queued;
    }

    /// @brief Sends what connection @p cid has queued as one `changes` event
    ///        through `postHere`, and closes its window. On the server strand.
    /// @param cid Connection whose queue is sent.
    void flushChanges(ConnectionId cid) {
        auto found = _writers.find(cid);
        if (found == _writers.end()) {
            return;
        }
        ConnectionOutbox& outbox = found->second;
        if (outbox.windowTimer != 0) {
            _strandTimer->cancel(outbox.windowTimer);
        }
        outbox.window = 0;
        outbox.windowTimer = 0;
        if (outbox.queued.empty()) {
            return;
        }
        std::string envelope;
        ::morph::wire::BodyForm const form = bodyFormOf(cid);
        if (auto shared = outbox.queued.takeShared()) {
            // The event is a function of the body and the form alone, so the first recipient's encoding in a form is
            // every recipient's in that form.
            auto& event = shared->events.at(static_cast<std::size_t>(form));
            if (!event) {
                event = changesEvent(shared->body, form);
            }
            envelope = shared.use_count() == 1 ? std::move(*event) : *event;
        } else {
            envelope = changesEvent(outbox.queued.take(), form);
        }
        // A watcher must never miss a change, so what does not fit even as whole types is a `resync`.
        if (oversized(cid, envelope)) {
            envelope = ::morph::wire::encode(::morph::wire::makeEvent(::morph::wire::kResyncTopic, "{}"));
        }
        postHere(cid, std::move(envelope));
    }

    /// @brief The `changes` event to send for @p body.
    ///
    /// The key count is bounded, the keys' size is not: past the envelope cap,
    /// the same records go as whole-type changes, which name what changed in a
    /// few bytes each.
    /// @param body The merged changes.
    /// @param form The recipient's body form.
    /// @return The encoded event; over `wire::kMaxEnvelopeBytes` only when the
    ///         whole-type form is too.
    [[nodiscard]] static std::string changesEvent(::morph::wire::ChangesBody const& body,
                                                  ::morph::wire::BodyForm form) {
        std::string envelope = changesEnvelope(body, form);
        if (envelope.size() <= ::morph::wire::kMaxEnvelopeBytes) {
            return envelope;
        }
        ::morph::wire::ChangesBody whole{.records = {}, .instances = body.instances};
        whole.records.reserve(body.records.size());
        for (::morph::effects::RecordChange const& change : body.records) {
            whole.records.push_back({.record = change.record, .keys = std::nullopt});
        }
        return changesEnvelope(whole, form);
    }

    /// @brief One recipient's share of a fan-out, merged as its queue would
    ///        merge it, for every recipient sent the same topics.
    /// @param share   The topics, as indices.
    /// @param records The fan-out's record changes, which @p share indexes.
    /// @param topics  The fan-out's instance topics, which @p share indexes.
    /// @return The merged body, its key count, and no event yet.
    [[nodiscard]] static std::shared_ptr<detail::SharedChanges> sharedBody(
        FanOutShare const& share, std::vector<::morph::effects::RecordChange> const& records,
        std::vector<::morph::wire::InstanceTopic> const& topics) {
        detail::ChangeCoalescer merged;
        for (FanOutRecord const pick : share.records) {
            merged.add(records.at(pick.change), pick.withKeys);
        }
        for (std::size_t const idx : share.instances) {
            merged.add(topics.at(idx));
        }
        return merged.share();
    }

    /// @brief The encoded `changes` event carrying @p body.
    /// @param body The changes.
    /// @param form The recipient's body form.
    /// @return The envelope.
    [[nodiscard]] static std::string changesEnvelope(::morph::wire::ChangesBody const& body,
                                                     ::morph::wire::BodyForm form) {
        return ::morph::wire::encode(
            ::morph::wire::makeEvent(::morph::wire::kChangesTopic, ::morph::json::write(body).value_or(std::string{})),
            form);
    }

    /// @brief Body of `post`. On the server strand.
    /// @param cid      Connection to write to.
    /// @param envelope The encoded envelope, within the size cap.
    void postHere(ConnectionId cid, std::string envelope) {
        noteOwner("RemoteServer::post");
        auto found = _writers.find(cid);
        if (found == _writers.end()) {
            return;
        }
        ConnectionOutbox& outbox = found->second;
        if (outbox.owesResync) {
            return;
        }
        std::size_t backlog = 0;
        try {
            backlog = outbox.writer.backlog ? outbox.writer.backlog() : 0;
        } catch (const std::exception& exc) {
            writeFailed(cid, exc.what());
            return;
        } catch (...) {
            writeFailed(cid, "unknown exception");
            return;
        }
        if (backlog > kEventBacklogHigh) {
            outbox.owesResync = true;
            return;
        }
        writeTo(cid, outbox, std::move(envelope));
    }

    /// @brief Body of `connectionDrained`. On the server strand.
    /// @param cid Connection whose backlog drained.
    void connectionDrainedHere(ConnectionId cid) {
        noteOwner("RemoteServer::connectionDrained");
        auto found = _writers.find(cid);
        if (found == _writers.end() || !found->second.owesResync) {
            return;
        }
        found->second.owesResync = false;
        writeTo(cid, found->second,
                ::morph::wire::encode(::morph::wire::makeEvent(::morph::wire::kResyncTopic, "{}")));
    }

    /// @brief Hands @p envelope to @p outbox's writer, catching what it
    ///        throws. On the server strand.
    /// @param cid      Connection the writer belongs to.
    /// @param outbox   The connection's writer state.
    /// @param envelope The encoded envelope.
    void writeTo(ConnectionId cid, ConnectionOutbox& outbox, std::string envelope) {
        try {
            outbox.writer.write(std::move(envelope));
        } catch (const std::exception& exc) {
            writeFailed(cid, exc.what());
        } catch (...) {
            writeFailed(cid, "unknown exception");
        }
    }

    /// @brief What a failed write to connection @p cid, or a failed read of
    ///        its backlog, does. On the server strand.
    ///
    /// The connection keeps its writer: the transport reports the connection
    /// gone through `closeConnection`, which drops it. Its watches go now: a
    /// connection that cannot be written to is sent no events, and the client
    /// sends its whole watch set again when it reconnects.
    /// @param cid    Connection whose `write` or `backlog` threw.
    /// @param reason The exception's message.
    void writeFailed(ConnectionId cid, std::string_view reason) {
        noteOwner("RemoteServer::writeFailed");
        ::morph::log::logWarn("[post] write to connection {} failed: {}", cid, reason);
        _watches.dropConnection(cid);
    }

    /// @brief Answers a `watch` or `unwatch` envelope. On the server strand,
    ///        after @p env's principal is stamped.
    ///
    /// Refused with an `err`: `cid == 0`, since an unscoped message has no
    /// connection whose watch set it could change; a connection already
    /// closed; and a body `readWatchBody` refuses. Otherwise `ok` with a
    /// `WatchReply` listing the topics not admitted, which `unwatch` never
    /// has. A topic listed twice in one body is judged, and reported, once.
    /// Topics past `wire::kMaxWatchTopics` on the connection are refused.
    /// @param env   The envelope, its principal the verified one.
    /// @param reply Reply sink, invoked once.
    /// @param cid   Connection the envelope arrived on.
    void handleWatch(const ::morph::wire::Envelope& env, const std::function<void(std::string)>& reply,
                     ConnectionId cid) {
        noteOwner("RemoteServer::watch");
        if (cid == 0) {
            reply(::morph::wire::encode(::morph::wire::makeErr(env.kind + " needs a connection", env.callId)));
            return;
        }
        if (!_connectionScopes.contains(cid)) {
            reply(::morph::wire::encode(::morph::wire::makeErr("connection closed", env.callId)));
            return;
        }
        auto body = ::morph::wire::readWatchBody(env.body);
        if (!body) {
            reply(::morph::wire::encode(::morph::wire::makeErr(body.error(), env.callId)));
            return;
        }
        ::morph::wire::WatchReply refused;
        if (env.kind == ::morph::wire::kUnwatchKind) {
            _watches.remove(cid, *body);
        } else {
            ::morph::wire::WatchBody admitted{.records = {}, .instances = {}, .replace = body->replace};
            try {
                std::set<std::string_view> seenRecords;
                for (auto const& record : body->records) {
                    if (seenRecords.insert(record).second) {
                        (mayWatchRecord(env.session, record) ? admitted.records : refused.refusedRecords)
                            .push_back(record);
                    }
                }
                std::set<std::pair<std::string_view, std::string_view>> seenInstances;
                for (auto const& topic : body->instances) {
                    if (seenInstances.emplace(topic.modelType, topic.primary).second) {
                        (mayWatchInstance(env.session, topic.modelType) ? admitted.instances
                                                                        : refused.refusedInstances)
                            .push_back(topic);
                    }
                }
            } catch (...) {
                // `add` never runs, and it is what forgets an idle session's answers: forget them here, or the
                // answers cached before the throw outlive a right given since, one entry per token.
                _watches.forgetIdle(env.session);
                throw;
            }
            auto overCap =
                _watches.add(cid, admitted, detail::Watch{.context = env.session, .principal = env.session.principal});
            std::ranges::move(overCap.refusedRecords, std::back_inserter(refused.refusedRecords));
            std::ranges::move(overCap.refusedInstances, std::back_inserter(refused.refusedInstances));
        }
        reply(::morph::wire::encode(
            ::morph::wire::makeOk(env.callId, ::morph::json::write(refused).value_or(std::string{}))));
    }

    /// @brief Answers an admission question through the watch table's cache.
    ///        On the server strand.
    ///
    /// Cached per verified principal and token, since two tokens of one
    /// principal may carry different claims. A caller with no verified
    /// principal is judged afresh each time: an authorizer that does not
    /// authenticate may still tell such callers apart by their token.
    /// @tparam Judge Callable `() -> bool`, the uncached answer.
    /// @param session The `watch` envelope's session, its principal the verified one.
    /// @param kind    What @p name names.
    /// @param name    A registered record's wire name or model type name.
    /// @param judge   Decides when no answer is cached.
    /// @return The answer.
    template <class Judge>
    [[nodiscard]] bool cachedAdmission(const ::morph::session::Context& session, detail::AdmissionTopic kind,
                                       std::string_view name, Judge judge) {
        bool const cacheable = !session.principal.empty();
        if (cacheable) {
            if (auto const cached = _watches.admission(session, kind, name)) {
                return *cached;
            }
        }
        bool const admitted = judge();
        if (cacheable) {
            _watches.noteAdmission(session, kind, name, admitted);
        }
        return admitted;
    }

    /// @brief Whether @p session's principal may watch record type @p record:
    ///        whether it may run at least one action whose result holds it.
    ///        On the server strand.
    ///
    /// Each holding action is authorized as `authorize(session, modelType,
    /// actionId)` against every model type it is registered under in this
    /// server's dispatcher; which actions hold the record comes from the
    /// process effects registry. A name no record has is refused without
    /// caching, so a peer cannot grow the cache with names it makes up.
    /// @param session The `watch` envelope's session, its principal the verified one.
    /// @param record  The record's wire name.
    /// @return True when the record may be watched.
    /// @throws morph::model::EffectsRegistrationError when the registered
    ///         records and effects are invalid.
    [[nodiscard]] bool mayWatchRecord(const ::morph::session::Context& session, std::string_view record) {
        if (::morph::effects::recordNamed(record) == nullptr) {
            return false;
        }
        return cachedAdmission(session, detail::AdmissionTopic::record, record, [&] {
            for (auto const& actionId : ::morph::effects::actionsHolding(record)) {
                for (auto const& modelType : _dispatcher.modelsOf(actionId)) {
                    if (authorizes(session, modelType, actionId)) {
                        return true;
                    }
                }
            }
            return false;
        });
    }

    /// @brief Whether @p session's principal may watch keyed instances of
    ///        @p modelType. On the server strand.
    ///
    /// Three conditions: the model type is registered here (refused without
    /// caching otherwise); the principal may run at least one of its actions,
    /// `authorize(session, modelType, actionId)`, cached as for a record; and
    /// `authorizeInstance(session, modelType, {}, 0, "")` admits it. The last
    /// carries no instance id, because the instance may not exist yet, and no
    /// owner, because a shared instance has none.
    /// @param session   The `watch` envelope's session, its principal the verified one.
    /// @param modelType The topic's model type.
    /// @return True when the instance topic may be watched.
    [[nodiscard]] bool mayWatchInstance(const ::morph::session::Context& session, std::string_view modelType) {
        if (!_registry.contains(modelType)) {
            return false;
        }
        bool const mayRun = cachedAdmission(session, detail::AdmissionTopic::modelType, modelType, [&] {
            return std::ranges::any_of(_dispatcher.actionsOf(modelType), [&](std::string const& actionId) {
                return authorizes(session, modelType, actionId);
            });
        });
        return mayRun && _authorizer->authorizeInstance(session, modelType, {}, 0, {});
    }

    /// @brief Registers a drain waiter, or answers it at once. On the server strand.
    /// @param deadline Longest time to wait for the in-flight count to reach zero.
    /// @param promise  Settled `true` at zero, `false` at the deadline.
    void addDrainWaiter(std::chrono::milliseconds deadline, const DrainPromise& promise) {
        if (_inFlight == 0 && !jobStepsRun()) {
            promise->resolve(true);
            return;
        }
        if (deadline.count() <= 0) {
            promise->resolve(false);
            return;
        }
        std::uint64_t const waiterId = ++_nextDrainWaiter;
        // Filed before its timer: the first timer makes a thread and its loop, which a process out of either cannot,
        // and the caller must be told that instead of waiting without a deadline.
        _drainWaiters.push_back(DrainWaiter{.id = waiterId, .promise = promise, .timer = 0});
        try {
            // The expiry is posted back, since the waiters are strand state and the timer fires on its I/O loop.
            _drainWaiters.back().timer = strandTimer().schedule(deadline, [this, weak = weak_from_this(), waiterId] {
                postFromTimer(weak, [waiterId](RemoteServer& self) { self.expireDrainWaiter(waiterId); });
            });
        } catch (...) {
            _drainWaiters.pop_back();
            promise->reject(std::current_exception());
        }
    }

    /// @brief Answers `false` to the drain waiter @p waiterId, if it is still
    ///        waiting. On the server strand.
    /// @param waiterId The waiter whose deadline elapsed.
    void expireDrainWaiter(std::uint64_t waiterId) {
        noteOwner("RemoteServer::drainedWithin");
        auto const found = std::ranges::find(_drainWaiters, waiterId, &DrainWaiter::id);
        if (found == _drainWaiters.end()) {
            return;
        }
        DrainPromise const promise = found->promise;
        _drainWaiters.erase(found);
        promise->resolve(false);
    }

    /// @brief Counts one execute's reply as sent, and answers every drain
    ///        waiter once none is left in flight. On the server strand.
    void executeFinished() {
        noteOwner("RemoteServer::executeFinished");
        _inFlight -= 1;
        ::morph::observe::detail::emitMetric(::morph::observe::Metric::executeInFlight,
                                             static_cast<double>(_inFlight));
        answerDrained();
    }

    /// @brief Whether a step of a job runs, or its outcome is not stored yet.
    /// @return True while one is held.
    [[nodiscard]] bool jobStepsRun() const { return _jobHost != nullptr && _jobHost->stepsRun(); }

    /// @brief Answers every drain waiter once no execute and no step is left. On the server strand.
    void answerDrained() {
        if (_inFlight != 0 || jobStepsRun() || _drainWaiters.empty()) {
            return;
        }
        auto waiters = std::move(_drainWaiters);
        _drainWaiters.clear();
        for (auto& waiter : waiters) {
            _strandTimer->cancel(waiter.timer);
            waiter.promise->resolve(true);
        }
    }

    /// One admitted execute, as `callFinished` and a cancel's lookup know it.
    struct CallTag {
        /// Connection the execute arrived on; `0` for unscoped.
        ConnectionId cid{0};
        /// The execute's own `callId`, as the client chose it.
        std::uint64_t callId{0};
        /// The run's stop source when the call is filed as cancellable, else
        /// null. Held, not just compared: it is what tells this call's entry
        /// from a later call's under a reused `callId`.
        std::shared_ptr<::core::async::StopSource> stop;
    };

    /// How one admitted execute is answered, exactly once: by whichever of the
    /// model strand's finish, the `executeTimeout` and a failed hand-off to the
    /// model's strand claims `finished` first. One allocation per call holds
    /// the flag, the reply and the tag that all three need.
    struct CallSettle {
        /// Set by the path that answers; every other path then does nothing.
        std::atomic_flag finished;
        /// Sends the reply to the caller.
        std::function<void(std::string)> reply;
        /// What `callFinished` withdraws and counts.
        CallTag tag;

        CallSettle(std::function<void(std::string)> sender, CallTag call)
            : reply{std::move(sender)}, tag{std::move(call)} {}

        /// Hands @p msg to the caller. A throw, a transport write that failed, is logged and dropped: the bookkeeping
        /// that follows a reply must run whether or not it could be written.
        void answer(std::string msg) const {
            try {
                reply(std::move(msg));
            } catch (const std::exception& exc) {
                ::morph::log::logError("[execute] a reply was not written: {}", exc.what());
            } catch (...) {
                ::morph::log::logError("[execute] a reply was not written");
            }
        }
    };

    /// Ends one admitted execute's bookkeeping once its reply has been sent:
    /// withdraws it from the cancellable calls, then counts it finished. On
    /// the server strand.
    /// @param tag The finished call.
    void callFinished(const CallTag& tag) {
        if (tag.stop) {
            auto const found = _cancellable.find(CancelKey{.cid = tag.cid, .callId = tag.callId});
            if (found != _cancellable.end() && found->second.stop == tag.stop) {
                _cancellable.erase(found);
            }
        }
        executeFinished();
    }

    /// Files an admitted Task execute so the caller that made it can cancel
    /// it. On the server strand, after the execute's own authorization.
    ///
    /// Keeps what that authorization decided on — the verified principal, the
    /// model and action types, the instance and its recorded owner — so a
    /// cancel is judged by the same gates, against the same facts, as the
    /// execute it stops. A second execute under the same `callId` on the same
    /// connection replaces the first's entry; `callFinished` removes only its
    /// own.
    /// @param tag   The call, with its stop source.
    /// @param env   The admitted execute, its principal already stamped.
    /// @param owner The instance's recorded owner.
    void fileCancellable(const CallTag& tag, const ::morph::wire::Envelope& env, const std::string& owner) {
        _cancellable.insert_or_assign(CancelKey{.cid = tag.cid, .callId = tag.callId},
                                      CancelTarget{.stop = tag.stop,
                                                   .principal = env.session.principal,
                                                   .modelType = env.modelType,
                                                   .actionType = env.actionType,
                                                   .modelId = env.modelId,
                                                   .owner = owner});
    }

    /// Requests stop on the execute a `cancel` names, if the cancel may stop
    /// it; otherwise does nothing. On the server strand.
    ///
    /// The call is looked up under the connection the cancel arrived on, so a
    /// connection reaches only its own calls. The cancel must then carry the
    /// execute's verified principal, and pass the execute's own gates —
    /// `authorize` for its types and `authorizeInstance` for its instance —
    /// as the cancel's caller. Every refusal is silent: the reply is the same
    /// `ok` an unknown or finished call gets.
    /// @param env The cancel, its principal already stamped.
    /// @param cid Connection it arrived on; `0` reaches no call.
    void cancelCall(const ::morph::wire::Envelope& env, ConnectionId cid) {
        if (cid == 0) {
            return;
        }
        auto const found = _cancellable.find(CancelKey{.cid = cid, .callId = env.cancelCallId});
        if (found == _cancellable.end()) {
            return;
        }
        CancelTarget const& target = found->second;
        if (env.session.principal != target.principal ||
            !authorizes(env.session, target.modelType, target.actionType) ||
            !_authorizer->authorizeInstance(env.session, target.modelType, target.actionType, target.modelId,
                                            target.owner)) {
            return;
        }
        auto const stop = target.stop;
        _cancellable.erase(found);
        // Runs the handler's stop callbacks here, on the server strand; each
        // resumes its coroutine through the handler's own resumer, on the
        // model's strand, as the execute timeout's stop does from its thread.
        static_cast<void>(stop->request_stop());
    }

    /// @brief Authenticates @p env's session and makes the verified identity
    ///        authoritative on it.
    ///
    /// A verifying `_authorizer` returns the principal it extracted from a
    /// valid token; that overwrites `env.session.principal` so model code
    /// reading `session::current()->principal` can trust it. If
    /// `authenticate()` returns `nullopt` the authorizer cannot vouch for the
    /// caller, so the client-asserted principal is cleared rather than passed
    /// through unverified — every envelope kind this is called for (register,
    /// attach, assign, instances, schemas, deregister, cancel, watch, unwatch,
    /// a service's kind) makes an authorization or ownership decision that
    /// must key on the verified identity, never the client's raw claim.
    /// `execute` does the same in `dispatchExecute`, from the principal its
    /// one `admit` returns. `hello`, which a client sends with no session, is not
    /// stamped. See docs/spec/security.md.
    ///
    /// It then compares the stamped principal with @p cid's baseline
    /// (`compareWithBaseline`).
    /// @param env Envelope whose `session.principal` is stamped or cleared in place.
    /// @param cid Connection @p env arrived on; `0` for unscoped.
    void stampVerifiedPrincipal(::morph::wire::Envelope& env, ConnectionId cid) {
        env.session.principal = verifiedPrincipal(env.session);
        compareWithBaseline(env.session.principal, cid);
    }

    /// @brief The principal `_authorizer` verifies from @p session, or empty
    ///        when it cannot vouch for one.
    /// @param session An envelope's session, its principal the client's claim.
    /// @return The verified principal, or an empty string.
    [[nodiscard]] std::string verifiedPrincipal(const ::morph::session::Context& session) const {
        auto verified = _authorizer->authenticate(session);
        return verified ? std::move(*verified) : std::string{};
    }

    /// @brief Compares @p principal with @p cid's baseline, dropping the
    ///        connection's watches when they differ. On the server strand.
    ///
    /// The baseline is the principal of the first envelope verified on the
    /// connection. A different one, including the empty principal of a token
    /// `authenticate` refuses, drops every watch @p cid holds and becomes the
    /// baseline: a watch was admitted for one principal, and must not keep
    /// delivering to another who now speaks on the same connection. A new
    /// token for the same principal keeps them. The changes queued for the
    /// connection are discarded, never sent: they were authorised for the
    /// previous principal. A connection that held any watch, or had changes
    /// queued, is sent one `resync` (`sendResync`), which covers them.
    /// `cid == 0` and a connection not open have no baseline.
    /// @param principal The envelope's verified principal, or empty.
    /// @param cid       Connection the envelope arrived on; `0` for unscoped.
    void compareWithBaseline(const std::string& principal, ConnectionId cid) {
        if (cid == 0 || !_connectionScopes.contains(cid)) {
            return;
        }
        auto const [baseline, first] = _principalBaselines.try_emplace(cid, principal);
        if (!first && baseline->second != principal) {
            bool const watched = _watches.topicCount(cid) != 0;
            bool const queued = discardChanges(cid);
            _watches.dropConnection(cid);
            baseline->second = principal;
            if (watched || queued) {
                sendResync(cid);
            }
        }
    }

    /// @brief The server's side of the procedures that run on it. Directory work is posted to the server strand,
    ///        holding the server; a server that is gone answers an attach `OperationCancelled` and drops a release.
    class ProcedureHost final : public ::morph::procedure::detail::IProcedureHost {
    public:
        /// @param server  The server, held weakly: a procedure's state does not keep it.
        /// @param strands Its model strands.
        /// @param timeout Its acquire timeout.
        /// @param timers  The timers its procedures wait on, which `stopTimers()` ends.
        /// @param jobs    Its jobs; null when it runs none.
        ProcedureHost(std::weak_ptr<RemoteServer> server, std::shared_ptr<::morph::exec::detail::ModelStrands> strands,
                      std::chrono::milliseconds timeout,
                      std::shared_ptr<::morph::procedure::detail::LazyTimeouts> timers,
                      std::shared_ptr<::morph::jobs::detail::Runner> const& jobs)
            : _server{std::move(server)},
              _strands{std::move(strands)},
              _timeout{timeout},
              _timeouts{std::move(timers)} {
            if (jobs) {
                _desk = std::make_shared<::morph::jobs::detail::Desk>(
                    ::morph::jobs::detail::Desk{.runner = jobs, .operated = operatedOn(_server)});
            }
        }

        void attachShared(std::string typeId, std::string primary, Factory factory, Attached done) override {
            static_cast<void>(factory);
            auto const self = _server.lock();
            if (!self) {
                done({}, std::make_exception_ptr(::core::async::OperationCancelled{}));
                return;
            }
            self->_strand.postTask(
                [self, typeId = std::move(typeId), primary = std::move(primary), done = std::move(done)] {
                    ::morph::procedure::detail::SharedRef ref;
                    std::exception_ptr error;
                    try {
                        ref = self->attachForProcedure(typeId, primary);
                    } catch (...) {
                        error = std::current_exception();
                    }
                    done(std::move(ref), error);
                });
        }

        void releaseShared(::morph::exec::detail::ModelId mid) override {
            if (auto const self = _server.lock()) {
                self->_strand.postTask([self, mid] { self->releaseInstance(mid); });
            }
        }

        [[nodiscard]] std::shared_ptr<::morph::exec::detail::ModelStrands> strands() const override {
            return _strands;
        }

        [[nodiscard]] std::shared_ptr<::morph::async::detail::TimeoutScheduler> timeouts() override {
            return _timeouts->get();
        }

        [[nodiscard]] std::chrono::milliseconds acquireTimeout() const override { return _timeout; }

        [[nodiscard]] std::shared_ptr<::morph::jobs::detail::Desk const> jobs() const override { return _desk; }

    private:
        /// What asks the server's authorizer, on the server strand, which kinds of job a caller operates.
        static decltype(::morph::jobs::detail::Desk::operated) operatedOn(std::weak_ptr<RemoteServer> const& server) {
            return [server](::morph::session::Context caller, std::vector<::morph::jobs::JobKind> kinds,
                            ::morph::jobs::detail::Desk::Kinds answer) {
                auto const self = server.lock();
                if (!self) {
                    answer(std::unexpected(std::make_exception_ptr(::core::async::OperationCancelled{})));
                    return;
                }
                self->_strand.postTask([self, caller = std::move(caller), kinds = std::move(kinds),
                                        answer = std::move(answer)]() mutable {
                    try {
                        std::erase_if(kinds, [&](::morph::jobs::JobKind const& kind) {
                            return !self->_authorizer->operatesJobs(caller, kind.modelType, kind.actionType);
                        });
                    } catch (...) {
                        answer(std::unexpected(std::current_exception()));
                        return;
                    }
                    answer(std::move(kinds));
                });
            };
        }

        std::weak_ptr<RemoteServer> _server;
        std::shared_ptr<::morph::exec::detail::ModelStrands> _strands;
        std::chrono::milliseconds _timeout;
        std::shared_ptr<::morph::procedure::detail::LazyTimeouts> _timeouts;
        std::shared_ptr<::morph::jobs::detail::Desk const> _desk;
    };

    /// @brief The procedures' host, made by the first Task handler that starts. On a model strand.
    /// @return The host.
    [[nodiscard]] std::shared_ptr<::morph::procedure::detail::IProcedureHost> procedureHost() {
        std::call_once(_procedureHostOnce, [this] {
            _procedureHost = std::make_shared<ProcedureHost>(
                weak_from_this(), _strands, _config.procedures.acquireTimeout, _procedureTimeouts, _jobs);
        });
        return _procedureHost;
    }

    /// @brief The server's side of the jobs that run on it. `now` is the only member that works without the server.
    class JobHost final : public ::morph::jobs::detail::IJobHost {
    public:
        /// @param config     The server's.
        /// @param dispatcher The server's; borrowed.
        JobHost(ServerConfig const& config, ::morph::model::detail::ActionDispatcher& dispatcher)
            : _clock{config.clock}, _clockRecheck{config.clockRecheck}, _dispatcher{dispatcher} {}

        /// @brief Names the server, once it can be held.
        /// @param server The server.
        void bind(std::weak_ptr<RemoteServer> server) {
            std::scoped_lock const lock{_mtx};
            if (!_bound) {
                _server = std::move(server);
                _bound = true;
            }
        }

        /// @brief Lets no further step start.
        void close() {
            std::scoped_lock const lock{_mtx};
            _closed = true;
        }

        /// @brief Whether a step holds the server.
        /// @return True while one does.
        [[nodiscard]] bool stepsRun() const {
            std::scoped_lock const lock{_mtx};
            return _steps != 0;
        }

        [[nodiscard]] std::shared_ptr<void> hold() override {
            std::scoped_lock const lock{_mtx};
            auto server = _closed ? nullptr : _server.lock();
            if (!server) {
                return nullptr;
            }
            auto held = std::make_shared<Held>(std::move(server));
            _steps += 1;
            return held;
        }

        [[nodiscard]] ::morph::time::DateTime now() const override {
            return _clock ? _clock() : ::morph::time::DateTime::now();
        }

        [[nodiscard]] std::chrono::milliseconds clockRecheck() const override { return _clockRecheck; }

        void open(::morph::jobs::detail::StepCall const& call,
                  std::function<void(::morph::jobs::detail::OpenedStep)> done) override {
            auto self = server();
            auto& strand = self->_strand;
            strand.postTask([self = std::move(self), &call, done = std::move(done)] {
                ::morph::jobs::detail::OpenedStep opened;
                try {
                    opened = self->openStep(call);
                } catch (...) {
                    opened = {};
                    opened.error = std::current_exception();
                }
                done(std::move(opened));
            });
        }

        void announce(::morph::effects::Changes changes, std::string const& principal) override {
            auto self = server();
            auto& strand = self->_strand;
            strand.postTask([self = std::move(self), changes = std::move(changes), principal]() mutable {
                self->fanOut(std::move(changes), 0, principal);
            });
        }

        void tell(::morph::jobs::detail::Notice notice) override {
            std::shared_ptr<RemoteServer> self;
            {
                std::scoped_lock const lock{_mtx};
                self = _server.lock();
            }
            if (!self) {
                return;
            }
            auto& strand = self->_strand;
            strand.postTask([self = std::move(self), notice = std::move(notice)] { self->tellOfJob(notice); });
        }

        [[nodiscard]] std::string errorText(std::exception const& error,
                                            ::morph::jobs::detail::StepCall const& call) override {
            return server()->redactedText(error, {.category = kLogError,
                                                  .requestId = call.session.requestId,
                                                  .modelType = call.action->modelType,
                                                  .actionType = call.action->actionType});
        }

        [[nodiscard]] ::morph::model::detail::ActionDispatcher& dispatcher() override { return _dispatcher; }

        [[nodiscard]] std::shared_ptr<::morph::procedure::detail::IProcedureHost> procedures() override {
            return server()->procedureHost();
        }

        [[nodiscard]] ::morph::table::TableRuntime const* tables() override { return &server()->_tableRuntime; }

    private:
        /// One step's reference to the server, which counts for its drain.
        struct Held {
            explicit Held(std::shared_ptr<RemoteServer> server) : self{std::move(server)} {}
            Held(Held const&) = delete;
            Held& operator=(Held const&) = delete;
            Held(Held&&) = delete;
            Held& operator=(Held&&) = delete;
            // NOLINTNEXTLINE(bugprone-exception-escape): what may throw is the post; it has no recovery in a destructor.
            ~Held() {
                self->_jobHost->stepEnded();
                auto& strand = self->_strand;
                strand.postTask([server = std::move(self)] { server->answerDrained(); });
            }
            std::shared_ptr<RemoteServer> self;
        };

        void stepEnded() {
            std::scoped_lock const lock{_mtx};
            _steps -= 1;
        }

        /// The server, which a step holds.
        [[nodiscard]] std::shared_ptr<RemoteServer> server() const {
            std::scoped_lock const lock{_mtx};
            return std::shared_ptr<RemoteServer>{_server};
        }

        std::function<::morph::time::DateTime()> const _clock;
        std::chrono::milliseconds const _clockRecheck;
        ::morph::model::detail::ActionDispatcher& _dispatcher;
        mutable std::mutex _mtx;
        std::weak_ptr<RemoteServer> _server;
        bool _bound = false;
        bool _closed = false;
        std::size_t _steps = 0;
    };

    /// @brief Starts the jobs with the first envelope, for a transport that did not call `wakeJobs()`.
    void startJobs() {
        if (_jobs && !_jobsStarted.exchange(true, std::memory_order_relaxed)) {
            wakeJobs();
        }
    }

    /// @brief Authorizes a job's step and finds or makes its instance. On the server strand.
    /// @param call The step.
    /// @return The instance, or that the principal was refused.
    /// @throws morph::procedure::ProcedureLimitError if a shared instance would exceed `LimitPolicy::maxLiveModels`.
    ::morph::jobs::detail::OpenedStep openStep(::morph::jobs::detail::StepCall const& call) {
        noteOwner("RemoteServer::openStep");
        auto const& action = *call.action;
        ::morph::jobs::detail::OpenedStep refused;
        refused.unauthorized = true;
        if (!_authorizer->authorizeJob(call.session, action.modelType, action.actionType)) {
            return refused;
        }
        ::morph::jobs::detail::OpenedStep opened;
        std::string owner;
        if (action.instanceKey != nullptr) {
            opened.ref = attachForProcedure(action.modelType, action.instanceKey(call.payload));
            opened.shared = true;
            owner = _instances.find(opened.ref.mid)->owner;
        } else {
            opened.ref.holder = _registry.create(action.modelType);
            opened.ref.mid = ::morph::exec::detail::ModelId{nextOpaqueId()};
            if (_config.logProvider) {
                if (auto log = _config.logProvider(action.modelType, call.jobId)) {
                    opened.ref.holder->attachActionLog(std::move(log), call.jobId);
                }
            }
        }
        bool allowed = false;
        try {
            allowed = _authorizer->authorizeInstance(call.session, action.modelType, action.actionType,
                                                     opened.ref.mid.v, owner);
        } catch (...) {
            if (opened.shared) {
                releaseInstance(opened.ref.mid);
            }
            throw;
        }
        if (!allowed) {
            if (opened.shared) {
                releaseInstance(opened.ref.mid);
            }
            return refused;
        }
        return opened;
    }

    /// @brief A procedure's acquire of one shared instance: attaches to the live instance filed under
    ///        `(typeId, primary)`, or creates and files one, as an `attach` envelope that misses does. On the server
    ///        strand.
    /// @param typeId  The model's type id.
    /// @param primary The key.
    /// @return The reference, with the hydration state when this call created the instance.
    /// @throws morph::procedure::ProcedureLimitError if creating it would exceed `LimitPolicy::maxLiveModels`.
    ::morph::procedure::detail::SharedRef attachForProcedure(std::string const& typeId, std::string const& primary) {
        if (primary.empty()) {
            throw ::morph::model::detail::RequestError("acquire requires a primary key");
        }
        detail::DirectoryKey dirKey{typeId, primary};
        if (auto const attached = _instances.attach(dirKey)) {
            return {.mid = *attached, .holder = _instances.find(*attached)->holder, .created = nullptr};
        }
        LimitPolicy const& limits = _config.limits;
        // Checked before the construction too, so a server at its cap runs no model constructor or log provider for
        // an instance it is about to refuse; checked again after them, since they are host code.
        if (limits.maxLiveModels != 0 && _instances.size() >= limits.maxLiveModels) {
            throw ::morph::procedure::ProcedureLimitError{"too many models"};
        }
        std::shared_ptr<::morph::model::detail::IModelHolder> holder = _registry.create(typeId, primary);
        if (_config.logProvider) {
            if (auto log = _config.logProvider(typeId, primary)) {
                holder->attachActionLog(std::move(log), primary);
            }
        }
        // Checked again: the construction and the log provider are host code that may have filed this key.
        if (auto const attached = _instances.attach(dirKey)) {
            return {.mid = *attached, .holder = _instances.find(*attached)->holder, .created = nullptr};
        }
        if (limits.maxLiveModels != 0 && _instances.size() >= limits.maxLiveModels) {
            throw ::morph::procedure::ProcedureLimitError{"too many models"};
        }
        ::morph::exec::detail::ModelId const fresh{nextOpaqueId()};
        _instances.insertShared(fresh, holder, std::move(dirKey));
        return {.mid = fresh, .holder = std::move(holder), .created = _instances.find(fresh)->hydration};
    }

    /// @brief Releases one reference to @p mid, destroying it at zero. On the server strand.
    ///
    /// A private instance carries no attachments and is erased outright. A
    /// shared instance is erased, and removed from the directory, only when its
    /// last attachment goes away, so one client's `deregister` or dropped
    /// connection never tears an instance out from under another client still
    /// using it.
    ///
    /// The release that destroys an instance whose model registered a reclaim action (`BRIDGE_REGISTER_RECLAIM`)
    /// hands the instance to `reclaim`, which runs that action on it before it goes.
    /// @param mid Instance to release.
    void releaseInstance(::morph::exec::detail::ModelId mid) {
        auto const* inst = _instances.find(mid);
        if (inst == nullptr) {
            return;
        }
        std::shared_ptr<::morph::model::detail::IModelHolder> holder = inst->holder;
        std::string owner = inst->owner;
        std::optional<detail::DirectoryKey> sharedKey = inst->sharedKey;
        if (_instances.release(mid) == detail::InstanceDirectory::Release::destroyed) {
            reclaim(mid, std::move(holder), std::move(owner), std::move(sharedKey));
        }
    }

    /// @brief Runs the reclaim action of a destroyed instance's model on it, then lets the instance go. On the
    ///        server strand.
    ///
    /// Without a reclaim action the instance goes here, as the directory's release left it. With one, the action is
    /// posted to the instance's strand and enters its action gate behind any action still running there, under the
    /// principal the instance was registered for, with the origin `reclaim`. Its declared effects are fanned out with
    /// no caller, as an execute's are. A failure is logged; the instance goes either way, on its strand, once the
    /// action is done. The directory no longer holds the instance, so nothing new reaches it meanwhile.
    /// @param mid       The destroyed instance's id.
    /// @param holder    The instance; the last reference to it.
    /// @param owner     The principal the instance was registered for; empty for a shared instance.
    /// @param sharedKey The key it was filed under; empty for a private instance.
    void reclaim(::morph::exec::detail::ModelId mid, std::shared_ptr<::morph::model::detail::IModelHolder> holder,
                 std::string owner, std::optional<detail::DirectoryKey> sharedKey) {
        ::morph::effects::ReclaimSource const* source = nullptr;
        try {
            source = ::morph::effects::detail::resolved().reclaimOf(holder->type());
        } catch (const std::exception& exc) {
            ::morph::log::logError("[reclaim] the reclaim actions are not readable: {}", exc.what());
        }
        if (source == nullptr) {
            return;
        }
        if (_dispatcher.dispatchesAsync(source->model, source->action)) {
            ::morph::log::logError("[reclaim] {} is a Task handler and does not run on reclaim; {} goes without it",
                                   source->action, source->model);
            return;
        }
        // A server no one holds any more is being torn down, and its instances go with it.
        std::shared_ptr<RemoteServer> self = weak_from_this().lock();
        if (self == nullptr) {
            return;
        }
        auto run = std::make_shared<ReclaimRun>(ReclaimRun{.self = std::move(self),
                                                           .holder = std::move(holder),
                                                           .source = *source,
                                                           .owner = std::move(owner),
                                                           .sharedKey = std::move(sharedKey),
                                                           .mid = mid});
        _strands->post(mid, [run] {
            auto& gate = run->holder->actionGate();
            if (gate.tryEnter()) {
                runReclaim(run);
                return;
            }
            gate.enter([run] { runReclaim(run); });
        });
    }

    /// Everything a reclaim carries from the server strand to the instance's strand.
    struct ReclaimRun {
        std::shared_ptr<RemoteServer> self;
        /// The instance, until the reclaim lets it go.
        std::shared_ptr<::morph::model::detail::IModelHolder> holder;
        ::morph::effects::ReclaimSource source;
        std::string owner;
        std::optional<detail::DirectoryKey> sharedKey;
        ::morph::exec::detail::ModelId mid{};
    };

    /// Runs a reclaim action once it holds the instance's action gate, announces what it changed, leaves the gate,
    /// and lets the instance go in a task of its own on the same strand. On the instance's strand.
    ///
    /// The instance goes in a later task, not here: this may be running inside the gate's own queue, which belongs
    /// to the instance.
    static void runReclaim(const std::shared_ptr<ReclaimRun>& run) {
        MORPH_ZONE("RemoteServer::reclaim");
        std::string result;
        bool succeeded = false;
        try {
            ::morph::session::Context context;
            context.principal = run->owner;
            ::morph::session::RunOrigin const origin{.kind = "reclaim", .text = {}};
            ::morph::session::detail::ScopedContext const scoped{context};
            ::morph::session::detail::ScopedOrigin const originScope{&origin};
            ::morph::table::TableRuntimeScope const tableScope{run->self->_tableRuntime};
            result = run->self->_dispatcher.dispatch(run->source.model, run->source.action, *run->holder, "{}");
            succeeded = true;
        } catch (const std::exception& exc) {
            ::morph::log::logError("[reclaim] {} on a reclaimed {} failed: {}", run->source.action, run->source.model,
                                   exc.what());
        } catch (...) {
            ::morph::log::logError("[reclaim] {} on a reclaimed {} failed: unknown exception", run->source.action,
                                   run->source.model);
        }
        if (succeeded) {
            try {
                auto changes = ::morph::effects::detail::deriveChangesWith(
                    ::morph::effects::detail::resolved(), run->source.action, result, [&run] {
                        return ::morph::effects::InstanceChange{
                            .modelType = run->source.model,
                            .instance = run->mid.v,
                            .primary = run->sharedKey ? run->sharedKey->second : std::string{}};
                    });
                if (!changes.empty()) {
                    run->self->_strand.postTask(
                        [self = run->self, changes = std::move(changes), principal = run->owner]() mutable {
                            self->fanOut(std::move(changes), 0, principal);
                        });
                }
            } catch (const std::exception& exc) {
                ::morph::log::logError("[reclaim] changes of {} not derived: {}", run->source.action, exc.what());
            }
        }
        run->holder->actionGate().leave();
        run->self->_strands->post(run->mid, [gone = std::move(run->holder)] {});
    }

    /// @brief Drops one of @p cid's references to @p mid and releases the
    ///        instance by that one reference. On the server strand.
    ///
    /// A scoped connection releases only a reference it holds: if @p cid's
    /// scope records none for @p mid — it never attached it, already released
    /// every reference it had, or its scope is closed — nothing is released,
    /// because the reference that would go belongs to another connection.
    /// The unscoped path (`cid == 0`) records no references, so it always
    /// releases.
    /// @param mid Instance to release.
    /// @param cid Connection whose reference is being dropped; `0` for unscoped.
    void releaseScoped(::morph::exec::detail::ModelId mid, ConnectionId cid) {
        if (cid != 0) {
            auto scopeIter = _connectionScopes.find(cid);
            if (scopeIter == _connectionScopes.end()) {
                return;
            }
            auto refIter = scopeIter->second.find(mid);
            if (refIter == scopeIter->second.end()) {
                return;
            }
            refIter->second -= 1;
            if (refIter->second == 0) {
                scopeIter->second.erase(refIter);
            }
        }
        releaseInstance(mid);
    }

    /// @brief Whether @p cid holds at least one reference to @p mid. On the server strand.
    /// @param mid Instance asked about.
    /// @param cid Connection scope; `0` for unscoped, which records no references and is always answered `true`.
    /// @return `true` if @p cid is unscoped or its open scope records a reference to @p mid.
    [[nodiscard]] bool scopeHolds(::morph::exec::detail::ModelId mid, ConnectionId cid) const {
        if (cid == 0) {
            return true;
        }
        auto const scopeIter = _connectionScopes.find(cid);
        return scopeIter != _connectionScopes.end() && scopeIter->second.contains(mid);
    }

    /// @brief Whether `releaseScoped(mid, cid)` would destroy @p mid. On the server strand.
    /// @param mid Instance asked about.
    /// @param cid Connection whose reference would be dropped; `0` for unscoped.
    /// @return `true` if @p cid holds a reference to the live @p mid and it is the instance's last one.
    [[nodiscard]] bool releaseDestroys(::morph::exec::detail::ModelId mid, ConnectionId cid) const {
        const auto* inst = _instances.find(mid);
        return inst != nullptr && scopeHolds(mid, cid) && inst->attachCount <= 1;
    }

    /// @brief Records a new attachment of @p mid to @p cid. On the server strand.
    /// @param mid Instance being attached.
    /// @param cid Connection attaching it; `0` for unscoped (records nothing).
    /// @return `false` if @p cid's scope was already closed, in which case nothing was recorded.
    bool noteScopeAttach(::morph::exec::detail::ModelId mid, ConnectionId cid) {
        if (cid == 0) {
            return true;
        }
        auto scopeIter = _connectionScopes.find(cid);
        if (scopeIter == _connectionScopes.end()) {
            return false;
        }
        scopeIter->second[mid] += 1;
        return true;
    }

    /// @brief Attaches the configured `LogProvider`'s log to a freshly created
    ///        holder. On the server strand.
    /// @param holder Newly created instance.
    /// @param env    Envelope carrying `typeId` and `contextKey`.
    void attachLogIfConfigured(::morph::model::detail::IModelHolder& holder, const ::morph::wire::Envelope& env) {
        if (env.contextKey.empty() || !_config.logProvider) {
            return;
        }
        noteOwner("RemoteServer::attachLog");
        if (auto log = _config.logProvider(env.typeId, env.contextKey)) {
            holder.attachActionLog(std::move(log), env.contextKey);
        }
    }

    /// @brief Attaches to an already-live directory entry, if there is one. On the server strand.
    /// @param dirKey Directory key being acquired.
    /// @param env    Decoded request, for `callId`.
    /// @param reply  Reply sink; invoked only when this returns `true`.
    /// @param cid    Connection scope, or `0` for unscoped.
    /// @return `true` if an entry existed and @p reply was invoked; `false` to keep going.
    bool attachExisting(const detail::DirectoryKey& dirKey, const ::morph::wire::Envelope& env,
                        const std::function<void(std::string)>& reply, ConnectionId cid) {
        // `nullopt` covers both a plain directory miss and an instance whose
        // first action failed: `InstanceDirectory::attach` evicts the latter and
        // reports it as a miss, so the caller falls through to creating a fresh
        // instance either way. The evicted instance stays live and is torn down
        // normally by whoever created it.
        auto const attached = _instances.attach(dirKey);
        if (!attached) {
            return false;
        }
        auto const mid = *attached;
        if (!noteScopeAttach(mid, cid)) {
            releaseInstance(mid);
            reply(::morph::wire::encode(::morph::wire::makeErr("connection closed", env.callId)));
            return true;
        }
        reply(::morph::wire::encode(::morph::wire::makeOk(env.callId, {}, mid.v)));
        return true;
    }

    /// @brief Acquires (or creates) the shared instance for `(typeId, primary)`
    ///        and replies. On the server strand.
    ///
    /// The register-or-attach core shared by the `register` branch (when
    /// `shared` is set) and by `attach`. A shared instance is recorded with an
    /// **empty owner principal**: `IAuthorizer::authorizeInstance`'s documented
    /// `ownerPrincipal == ctx.principal` policy would otherwise reject every
    /// client but the one that created it, defeating cross-client sharing
    /// outright. Gating access to a shared model is therefore `authorize`'s job
    /// (per type and action) or the model's own — see docs/spec/security.md.
    ///
    /// The directory check, the construction, the `maxLiveModels` admission and
    /// the insert all run in this one strand task. Only host code this task
    /// itself calls — the model's construction, the log provider — can file the
    /// key in between, through `handleInline`, so the directory is checked
    /// again after it.
    ///
    /// @param env            Decoded request; uses `typeId`, `primary`, `contextKey`, `callId`.
    /// @param reply          Reply sink; always invoked exactly once.
    /// @param cid            Connection scope, or `0` for unscoped.
    /// @param releaseCurrent Instance to release once the target is confirmed
    ///                       acquired or about to be created (an `attach`
    ///                       re-point), or `ModelId{0}`. A throwing construction
    ///                       never touches it. The `maxLiveModels` admission
    ///                       counts the slot its release would free, so a sole
    ///                       holder's re-point can reuse it; a refused re-point
    ///                       never releases it.
    void acquireSharedInstance(const ::morph::wire::Envelope& env, const std::function<void(std::string)>& reply,
                               ConnectionId cid, ::morph::exec::detail::ModelId releaseCurrent) {
        // Before the directory: a text that is not a key of the type would be listed to every client of the type,
        // none of which could read it.
        _registry.requireKey(env.typeId, env.primary);
        detail::DirectoryKey dirKey{env.typeId, env.primary};
        if (attachExisting(dirKey, env, reply, cid)) {
            // A same-key re-attach lands on the exact mid attachExisting just
            // incremented, so releasing `releaseCurrent` here cancels only the
            // redundant reference that call took, never the caller's sole hold.
            // A different-key re-point releases the real old instance.
            if (releaseCurrent.v != 0U) {
                releaseScoped(releaseCurrent, cid);
            }
            return;
        }
        // Admission before the construction as well as after it: a server at its
        // cap runs no model constructor or log provider for an instance it is
        // about to refuse. The slot the re-point's own release would free counts.
        LimitPolicy const& limits = _config.limits;
        if (limits.maxLiveModels != 0) {
            std::size_t const freeing = releaseCurrent.v != 0U && releaseDestroys(releaseCurrent, cid) ? 1U : 0U;
            if (_instances.size() - freeing >= limits.maxLiveModels) {
                reply(::morph::wire::encode(::morph::wire::makeErr("too many models", env.callId)));
                return;
            }
        }
        // env.primary is this instance's directory key -- always non-empty here
        // (acquireSharedInstance is only reached for a shared/keyed
        // register-or-attach), so the model learns its own key once, at
        // construction, via IModelHolder::attachIdentity.
        auto holder = _registry.create(env.typeId, env.primary);
        attachLogIfConfigured(*holder, env);
        // Checked again: the construction and the log provider are host code,
        // and one that registers or attaches through `handleInline` runs that
        // request inline, on this strand, possibly filing this very key.
        if (attachExisting(dirKey, env, reply, cid)) {
            if (releaseCurrent.v != 0U) {
                releaseScoped(releaseCurrent, cid);
            }
            return;
        }
        ::morph::exec::detail::ModelId const fresh{nextOpaqueId()};
        // Admission counts the slot the re-point's own release would free, and
        // the release happens only once admitted: a refused re-point leaves the
        // caller holding what it held, as the client, told the attach failed,
        // believes it does.
        std::size_t const freed = releaseCurrent.v != 0U && releaseDestroys(releaseCurrent, cid) ? 1U : 0U;
        if (limits.maxLiveModels != 0 && _instances.size() - freed >= limits.maxLiveModels) {
            reply(::morph::wire::encode(::morph::wire::makeErr("too many models", env.callId)));
            return;
        }
        if (releaseCurrent.v != 0U) {
            releaseScoped(releaseCurrent, cid);
        }
        if (!noteScopeAttach(fresh, cid)) {
            reply(::morph::wire::encode(::morph::wire::makeErr("connection closed", env.callId)));
            return;
        }
        // Filed with one attachment, an empty owner (shared instances are
        // ownerless, by design -- see this function's doc comment) and its
        // hydration pending, so the first action's outcome decides whether a
        // second client may ever be handed it.
        _instances.insertShared(fresh, std::move(holder), std::move(dirKey));
        reply(::morph::wire::encode(::morph::wire::makeOk(env.callId, {}, fresh.v)));
    }

    /// @brief Files a live, still-anonymous instance under a primary key, in
    ///        place. On the server strand.
    ///
    /// The existing holder of a key always wins: promoting onto a key another
    /// instance already holds is a silent no-op rather than a displacement.
    /// Symmetrically, an instance that already holds a *different* real key is
    /// left exactly where it is — also a silent no-op — since instances never
    /// change key (docs/spec/core/shared_instances.md); only a `mid` that has
    /// never held a directory key can ever be promoted. This server hands every
    /// keyed instance its own key once, at construction, through
    /// `_registry.create(typeId, primary)` -> `IModelHolder::attachIdentity`,
    /// and never updates it — so an instance evicted from its key as poisoned
    /// stays ineligible even though the directory no longer files it anywhere.
    /// @param env Decoded request; uses `typeId`, `primary`, `modelId`.
    /// @throws morph::model::detail::RequestError if `primary` is not a key of the type.
    void applyAssign(const ::morph::wire::Envelope& env) {
        if (env.primary.empty()) {
            return;
        }
        _registry.requireKey(env.typeId, env.primary);
        // A no-op unless the instance is live, has never held a directory key,
        // and the key is free -- `InstanceDirectory::promote` holds the guards.
        (void)_instances.promote(::morph::exec::detail::ModelId{env.modelId},
                                 detail::DirectoryKey{env.typeId, env.primary});
    }

    /// @brief Names the fields `(modelType, actionType)`'s served schema marks
    ///        `required` that @p body does not carry a key for.
    ///
    /// The whole of `PayloadCompleteness::RequireDeclaredFields`. Presence is
    /// judged on the **key**, not on the decoded value, because that is the
    /// only question the action codec cannot answer: `fromJson` turns an
    /// absent field and an explicitly-sent zero into the same action, which is
    /// exactly why a renamed field survives `validate()`.
    ///
    /// Conservative in both directions. A `body` that is not a JSON object at
    /// all reports nothing missing — malformed JSON is `fromJson`'s error to
    /// raise, with a better message, a moment later — and an action with no
    /// published requirement (`requiredFieldsFor` returning `nullptr`)
    /// contributes no rule, since the gate enforces what the schema published
    /// and cannot enforce what it could not publish.
    ///
    /// @param modelType  Model type-id from the envelope.
    /// @param actionType Action type-id from the envelope.
    /// @param body       The `execute` envelope's opaque payload JSON.
    /// @return A comma-separated list of missing field names, or `""` when
    ///         nothing is missing or nothing is checkable.
    [[nodiscard]] std::string missingRequiredFields(const std::string& modelType, const std::string& actionType,
                                                    const std::string& body) const {
        const auto* required = _dispatcher.requiredFieldsFor(modelType, actionType);
        if (required == nullptr || required->empty()) {
            return {};
        }
        glz::generic_u64 dom{};
        if (glz::read_json(dom, body) || !dom.is_object()) {
            return {};
        }
        std::string missing;
        for (const auto& field : *required) {
            if (!dom.contains(field)) {
                if (!missing.empty()) {
                    missing += ", ";
                }
                missing += field;
            }
        }
        return missing;
    }

    /// @brief Answers an `instances` request with the live shared keys of a
    ///        type. On the server strand.
    /// @param env   Decoded request; uses `typeId` and `callId`.
    /// @param reply Reply sink; always invoked exactly once.
    void handleInstances(const ::morph::wire::Envelope& env, const std::function<void(std::string)>& reply) {
        reply(::morph::wire::encode(::morph::wire::makeOk(
            env.callId, ::morph::json::write(_instances.keysOfType(env.typeId)).value_or(std::string{}))));
    }

    /// @brief Replies to an envelope that did not decode, and logs it. On the
    ///        server strand.
    ///
    /// The one server-side record of a request that never dispatched at all. A
    /// client that swallows its own error (or is malformed precisely because it
    /// is confused) would otherwise leave no trace here. The payload prefix is
    /// the most useful field for diagnosing *why* the client sent something
    /// malformed -- and the most likely to carry application data, so it is
    /// capped at kLogPayloadPreviewBytes rather than logged in full. See
    /// docs/spec/core/backend.md, "Server-side observability".
    /// @param msg   The raw message.
    /// @param error The decode exception's message.
    /// @param reply Reply sink.
    /// @param cid   Connection the message arrived on.
    static void replyUndecodable(const std::string& msg, const std::string& error,
                                 const std::function<void(std::string)>& reply, ConnectionId cid) {
        constexpr std::size_t kLogPayloadPreviewBytes = 256;
        std::string_view const preview =
            std::string_view{msg}.substr(0, std::min(msg.size(), kLogPayloadPreviewBytes));
        ::morph::log::logError(::morph::log::LogFields{.category = kLogDispatch},
                               "[dispatchMessage] undecodable envelope from connection {}: {} ({} bytes, "
                               "payload prefix: {}{})",
                               cid, error, msg.size(), preview, msg.size() > kLogPayloadPreviewBytes ? "..." : "");
        // With the id the message shows near its start, so the call it was meant for is answered: `0` matches none.
        reply(::morph::wire::encode(::morph::wire::makeErr(error, ::morph::wire::detail::peekCallId(msg))));
    }

    /// @brief Dispatches one decoded envelope, or replies to one that did not
    ///        decode. On the server strand: every envelope's body starts here.
    /// @param decoded The envelope, or its decode failure.
    /// @param reply   Reply sink; invoked exactly once, now or (for an admitted
    ///                `execute`) from the model's strand.
    /// @param cid     Connection scope; `0` means unscoped.
    void dispatchDecoded(Decoded decoded, std::function<void(std::string)>& reply, ConnectionId cid) {
        MORPH_ZONE("RemoteServer::dispatchMessage");
        noteOwner("RemoteServer::dispatch");
        if (!decoded.env) {
            replyUndecodable(decoded.raw, decoded.error, reply, cid);
            return;
        }
        MORPH_ZONE_TEXT(decoded.env->session.requestId);
        dispatchEnvelope(std::move(*decoded.env), reply, cid);
    }

    // One flat switch over the wire's `kind` discriminator. Splitting it would
    // scatter the authorization sequence each branch depends on across helpers,
    // with no reader benefit. On the server strand.
    // NOLINTNEXTLINE(readability-function-cognitive-complexity)
    void dispatchEnvelope(::morph::wire::Envelope env, std::function<void(std::string)>& reply, ConnectionId cid) {
        // One line per successfully-decoded request -- the point every kind
        // funnels through, so a client stuck mid-handshake (or one that never
        // sent anything) is distinguishable from one whose requests are
        // arriving normally. Deliberately omits the session principal (opt-in
        // territory: personal data in many deployments) and the payload body
        // (already covered, truncated, on the decode-failure path; logging every
        // successful body by default would be far higher volume and duplicate
        // what dispatch already records via the action log for execute). The
        // client's strings are cut to `log::kMaxLogFieldBytes`, as the record's
        // call fields are.
        {
            std::string kindCut;
            std::string typeIdCut;
            std::string modelTypeCut;
            std::string actionTypeCut;
            ::morph::log::logDebug(callFields(kLogDispatch, env),
                                   "[dispatchMessage] connection {}: kind={} callId={} typeId={} modelId={} "
                                   "modelType={} actionType={} bodyBytes={}",
                                   cid, ::morph::log::detail::boundedField(env.kind, kindCut), env.callId,
                                   ::morph::log::detail::boundedField(env.typeId, typeIdCut), env.modelId,
                                   ::morph::log::detail::boundedField(env.modelType, modelTypeCut),
                                   ::morph::log::detail::boundedField(env.actionType, actionTypeCut), env.body.size());
        }
        // Once shutdown has begun, new work is rejected fast — before any other
        // validation runs — while `deregister` (and any other kind) still flows
        // through unchanged, so a client can still tear its models down cleanly
        // during the drain window.
        if ((env.kind == "register" || env.kind == "execute" || env.kind == "attach") && _shuttingDown) {
            if (env.kind == "execute") {
                ::morph::observe::detail::emitRefusal(::morph::observe::RefusalReason::shuttingDown);
            }
            reply(::morph::wire::encode(::morph::wire::makeErr("server shutting down", env.callId)));
            return;
        }
        // A client whose release was refused gets that refusal for whatever it sends until a `hello` is accepted.
        if (auto const refused = _refusedReleases.find(cid);
            refused != _refusedReleases.end() && env.kind != "hello") {
            reply(::morph::wire::encode(::morph::wire::makeRefusalErr(refused->second, env.callId)));
            return;
        }
        startTimeFacts();
        try {
            if (env.kind == "register") {
                MORPH_ZONE("RemoteServer::register");
                MORPH_ZONE_TEXT(env.typeId);
                ::morph::observe::detail::emitMetric(::morph::observe::Metric::registerCount, 1.0);
                if (env.typeId.empty()) {
                    throw ::morph::model::detail::RequestError("register requires a typeId");
                }
                LimitPolicy const& limits = _config.limits;
                // Cheap early rejection, so a server already at its cap does not
                // pay for authorize()/authenticate() and a model construction it
                // is about to discard.
                //
                // Skipped for a *shared* register, which may well create nothing:
                // if the key is already live it only takes another reference, and
                // `maxLiveModels` caps live models, not attachments to them.
                if (limits.maxLiveModels != 0 && (!env.shared || env.primary.empty()) &&
                    _instances.size() >= limits.maxLiveModels) {
                    reply(::morph::wire::encode(::morph::wire::makeErr("too many models", env.callId)));
                    return;
                }
                // Authenticate the caller and make the verified identity
                // authoritative, exactly as dispatchExecute does for execute: a
                // verifying authorizer's returned principal overwrites
                // env.session.principal; a non-authenticating authorizer
                // (including allow-all) clears it, so the register decision
                // below — and the owner recorded from it — never key on the
                // client's unverified claim.
                stampVerifiedPrincipal(env, cid);
                // Bound *who may create* an instance. The default hook allows
                // all, so an unconfigured server registers any known type; a
                // deployer opts into gating registration by overriding
                // authorizeRegister. No instance is constructed on denial.
                if (!_authorizer->authorizeRegister(env.session, env.typeId)) {
                    reply(::morph::wire::encode(
                        ::morph::wire::makeErr(std::string{::morph::wire::kUnauthorizedMessage}, env.callId)));
                    return;
                }
                // A `shared` register naming a primary is a register-or-attach
                // against the directory; everything below is the private path.
                if (env.shared && !env.primary.empty()) {
                    acquireSharedInstance(env, reply, cid, ::morph::exec::detail::ModelId{0});
                    return;
                }
                // env.primary here is either empty (a private/anonymous instance
                // -- attachIdentity is then a no-op) or a caller-supplied
                // identity for a non-shared instance, which is still this
                // instance's own key to learn.
                auto holder = _registry.create(env.typeId, env.primary);
                attachLogIfConfigured(*holder, env);
                // find(), never operator[]: the scope may already be gone. A
                // client that registers and immediately drops its socket
                // closes its scope before this register runs, and operator[]
                // would resurrect it -- a scope nothing closes a second time, so
                // this model and every later one on the dead cid would be
                // unreclaimable, and with `maxLiveModels` set the server would
                // wedge at `err "too many models"`.
                if (cid != 0 && !_connectionScopes.contains(cid)) {
                    reply(::morph::wire::encode(::morph::wire::makeErr("connection closed", env.callId)));
                    return;
                }
                // Re-tested after the construction, which is host code: a model
                // constructor that registers another model through
                // `handleInline` runs that register inline, on this strand.
                if (limits.maxLiveModels != 0 && _instances.size() >= limits.maxLiveModels) {
                    reply(::morph::wire::encode(::morph::wire::makeErr("too many models", env.callId)));
                    return;
                }
                ::morph::exec::detail::ModelId const mid{nextOpaqueId()};
                if (cid != 0) {
                    _connectionScopes.at(cid)[mid] += 1;
                }
                // Private: no directory key, no sharing, no hydration tracking.
                // The owner is the principal stamped above, never the client's
                // raw claim; it is what lets `authorizeInstance` later deny a
                // different principal.
                _instances.insertPrivate(mid, std::move(holder), std::move(env.session.principal));
                reply(::morph::wire::encode(::morph::wire::makeOk(env.callId, {}, mid.v)));
            } else if (env.kind == "attach") {
                if (env.typeId.empty()) {
                    throw ::morph::model::detail::RequestError("attach requires a typeId");
                }
                if (env.primary.empty()) {
                    throw ::morph::model::detail::RequestError("attach requires a primary key");
                }
                stampVerifiedPrincipal(env, cid);
                if (!_authorizer->authorizeRegister(env.session, env.typeId)) {
                    reply(::morph::wire::encode(
                        ::morph::wire::makeErr(std::string{::morph::wire::kUnauthorizedMessage}, env.callId)));
                    return;
                }
                // Unscoped, the instance an attach gives up is released as a deregister releases it, so it passes
                // the same per-instance check first: knowing another principal's id must not be enough to end its
                // instance. A scoped connection gives up only a reference it holds.
                ::morph::exec::detail::ModelId const givenUp{env.modelId};
                if (const auto* inst = _instances.find(givenUp);
                    cid == 0 && inst != nullptr &&
                    !_authorizer->authorizeInstance(env.session, {}, {}, givenUp.v, inst->owner)) {
                    reply(::morph::wire::encode(
                        ::morph::wire::makeErr(std::string{::morph::wire::kUnauthorizedMessage}, env.callId)));
                    return;
                }
                acquireSharedInstance(env, reply, cid, givenUp);
            } else if (env.kind == "assign") {
                if (env.typeId.empty()) {
                    throw ::morph::model::detail::RequestError("assign requires a typeId");
                }
                // Mirrors "attach"'s gate: filing an instance into the shared
                // directory -- whether by creating it (register) or by
                // promoting one already live (assign) -- is bounds-checked
                // identically. Unlike "attach"/"register", assign never
                // constructs a model, but it still changes what a future
                // attacher of `primary` reaches, so it must not be reachable
                // by an unauthenticated or unauthorized caller either.
                stampVerifiedPrincipal(env, cid);
                if (!_authorizer->authorizeRegister(env.session, env.typeId)) {
                    reply(::morph::wire::encode(
                        ::morph::wire::makeErr(std::string{::morph::wire::kUnauthorizedMessage}, env.callId)));
                    return;
                }
                // Per-instance authorization, as for execute and deregister:
                // filing an instance under a key lets every later attacher of
                // that key reach it and keeps it alive past its owner, so the
                // instance's recorded owner must admit this caller.
                ::morph::exec::detail::ModelId const assigned{env.modelId};
                if (const auto* inst = _instances.find(assigned);
                    inst != nullptr &&
                    !_authorizer->authorizeInstance(env.session, env.typeId, {}, assigned.v, inst->owner)) {
                    reply(::morph::wire::encode(
                        ::morph::wire::makeErr(std::string{::morph::wire::kUnauthorizedMessage}, env.callId)));
                    return;
                }
                // A scoped connection files only an instance it holds a
                // reference to. Under an authorizer that records no owners,
                // the check above admits everyone, and an id learned from
                // elsewhere would otherwise still be enough to key someone
                // else's instance. Declined like the other no-op cases: `ok`,
                // nothing filed.
                if (!scopeHolds(assigned, cid)) {
                    reply(::morph::wire::encode(::morph::wire::makeOk(env.callId, {}, env.modelId)));
                    return;
                }
                // A key names its model type. An instance of another type filed
                // under it would answer that type's actions with a failed cast,
                // and, since the holder of a key always wins, keep a real
                // instance from ever taking the key.
                if (const auto* inst = _instances.find(assigned); inst != nullptr) {
                    auto const keyType = _registry.typeOf(env.typeId);
                    if (!keyType || *keyType != inst->holder->type()) {
                        reply(::morph::wire::encode(::morph::wire::makeErr(
                            "assign: the instance is not of the key's model type", env.callId)));
                        return;
                    }
                }
                applyAssign(env);
                reply(::morph::wire::encode(::morph::wire::makeOk(env.callId, {}, env.modelId)));
            } else if (env.kind == "instances") {
                if (env.typeId.empty()) {
                    throw ::morph::model::detail::RequestError("instances requires a typeId");
                }
                stampVerifiedPrincipal(env, cid);
                // Enumeration is a read channel over the directory: gate it with
                // `authorize` for the model type (empty action id) so a deployer
                // can refuse listing without refusing use. It discloses the live
                // key set to anyone admitted — see docs/spec/security.md.
                if (!_authorizer->authorize(env.session, env.typeId, {})) {
                    reply(::morph::wire::encode(
                        ::morph::wire::makeErr(std::string{::morph::wire::kUnauthorizedMessage}, env.callId)));
                    return;
                }
                handleInstances(env, reply);
            } else if (env.kind == "schemas") {
                if (env.typeId.empty()) {
                    throw ::morph::model::detail::RequestError("schemas requires a typeId");
                }
                stampVerifiedPrincipal(env, cid);
                // Gated exactly like `instances`, and for the same reason: a
                // description is a read channel over the model type, so
                // `authorize` with an empty action id lets a deployer refuse
                // *describing* a type without refusing *using* it. It is a
                // real disclosure — field names, bounds, rules and the
                // payload fingerprint of every action — so it must not be
                // reachable by a caller the server would not let execute.
                if (!_authorizer->authorize(env.session, env.typeId, {})) {
                    reply(::morph::wire::encode(
                        ::morph::wire::makeErr(std::string{::morph::wire::kUnauthorizedMessage}, env.callId)));
                    return;
                }
                reply(::morph::wire::encode(::morph::wire::makeOk(env.callId, _dispatcher.schemasJson(env.typeId))));
            } else if (env.kind == "deregister") {
                MORPH_ZONE("RemoteServer::deregister");
                ::morph::observe::detail::emitMetric(::morph::observe::Metric::deregisterCount, 1.0);
                ::morph::exec::detail::ModelId const mid{env.modelId};
                // The ownership check below compares the recorded owner against
                // env.session.principal, so that principal must be the verified
                // one: without the stamp a caller holding any token, or none,
                // could claim the owner's name and release the owner's instance.
                stampVerifiedPrincipal(env, cid);
                // Type-level gate, as for `instances`/`schemas`. A deregister
                // names no type, so both ids are empty; it lets a verifying
                // authorizer refuse a caller with no valid token outright.
                //
                // A connection giving up a reference it holds passes neither check: it may have signed in as someone
                // else, or out, since it took the reference, and nobody else can release it.
                bool const givesUpOwn = cid != 0 && scopeHolds(mid, cid);
                if (!givesUpOwn && !_authorizer->authorize(env.session, {}, {})) {
                    reply(::morph::wire::encode(
                        ::morph::wire::makeErr(std::string{::morph::wire::kUnauthorizedMessage}, env.callId)));
                    return;
                }
                // Per-instance authorization: consult the hook with the recorded
                // owner before destroying the instance. The default hook allows
                // all; an ownership-enforcing authorizer rejects a caller tearing
                // down an instance it does not own.
                if (const auto* inst = _instances.find(mid);
                    !givesUpOwn && inst != nullptr &&
                    !_authorizer->authorizeInstance(env.session, {}, {}, mid.v, inst->owner)) {
                    reply(::morph::wire::encode(
                        ::morph::wire::makeErr(std::string{::morph::wire::kUnauthorizedMessage}, env.callId)));
                    return;
                }
                // Release exactly the reference *this* connection (`cid`, the
                // scope the deregister request itself carries) holds, not
                // whichever connection happened to attach the instance last --
                // a shared instance may have several owning connections at once,
                // and crediting the release to the wrong one either strands a
                // reference nobody will ever decrement, or lets one connection's
                // deregister silently consume another's hold. A connection
                // holding no reference releases nothing and is still answered
                // `ok`, the reply an unknown id gets, so it does not tell a live
                // id this connection does not hold apart from one that is gone.
                releaseScoped(mid, cid);
                reply(::morph::wire::encode(::morph::wire::makeOk(env.callId)));
            } else if (env.kind == "execute") {
                // By reference, so the envelope is still here for this frame's catch to log the call's fields.
                dispatchExecute(env, reply, cid);
            } else if (env.kind == "cancel") {
                // Stamped before the ownership comparison in cancelCall, for
                // the reason deregister is: the comparison keys on the
                // verified principal, never on the client's claim.
                stampVerifiedPrincipal(env, cid);
                cancelCall(env, cid);
                // One answer whatever became of the call -- stopped, unknown,
                // finished, or another caller's -- so a cancel cannot be used
                // to learn which calls exist.
                reply(::morph::wire::encode(::morph::wire::makeOk(env.callId)));
            } else if (env.kind == "hello") {
                MORPH_ZONE("RemoteServer::hello");
                const std::uint32_t minV = _config.minProtocolVersion;
                const std::uint32_t maxV = _config.maxProtocolVersion;
                if (env.protocolVersion < minV || env.protocolVersion > maxV) {
                    reply(::morph::wire::encode(::morph::wire::makeErr("protocol version unsupported", env.callId)));
                } else if (auto const refused = judgeRelease(env, cid)) {
                    reply(::morph::wire::encode(::morph::wire::makeRefusalErr(*refused, env.callId)));
                } else {
                    ::morph::wire::ProtocolRange range{
                        .min = minV,
                        .max = maxV,
                        .capabilities = {std::string{::morph::wire::kCapabilityCancel}},
                        .release = _config.release ? std::optional{_config.release->own} : std::nullopt};
                    if (_config.rawBody) {
                        range.capabilities.emplace_back(::morph::wire::kCapabilityRawBody);
                    }
                    if (_config.binaryFrames) {
                        range.capabilities.emplace_back(::morph::wire::kCapabilityBinaryFrames);
                    }
                    std::string body = ::morph::json::write(range).value_or(std::string{});
                    // The reply itself is escaped: the client switches when it
                    // reads it, and reads both forms meanwhile. What this
                    // server writes to the connection after it takes the form
                    // the exchange settled.
                    reply(::morph::wire::encode(::morph::wire::makeOk(env.callId, std::move(body))));
                    settleBodyForm(env, cid);
                }
            } else if (env.kind == ::morph::wire::kWatchKind || env.kind == ::morph::wire::kUnwatchKind) {
                // Stamped first: the watch keeps the verified principal, and
                // admission decides on it.
                stampVerifiedPrincipal(env, cid);
                handleWatch(env, reply, cid);
            } else if (IEnvelopeService* const service = serviceFor(env.kind); service != nullptr) {
                // Stamped first, as for every built-in kind that authorises:
                // the service decides on the verified principal, never on the
                // client's claim.
                stampVerifiedPrincipal(env, cid);
                bindServices();
                reply(service->handle(env, *_authorizer, factsOf(cid)));
            } else {
                reply(::morph::wire::encode(::morph::wire::makeErr("unknown envelope kind: " + env.kind, env.callId)));
            }
        } catch (...) {
            // Any throw from the branches above — including one out of
            // `dispatchExecute`'s `authorize`/`authenticate`/`authorizeInstance`/
            // `missingRequiredFields` steps, all reachable, non-`noexcept` code
            // — becomes this call's `err` reply. Nothing is held across it: a
            // later execute for the same model is simply the next task on this
            // strand.
            reply(
                ::morph::wire::encode(failureReply(std::current_exception(), env.callId, callFields(kLogError, env))));
        }
    }

    // Admits an execute (`admitExecute`) and posts it to its model's strand.
    // Every refusal is counted once (`Metric::executeRefused`), before its
    // reply: a gate's refusal with that gate's reason, and a throw out of
    // admission as `admissionFailed`.
    //
    // @p env is moved into the run only once admission has passed every gate,
    // so a caller that catches a throw from admission still has it.
    void dispatchExecute(::morph::wire::Envelope& env, std::function<void(std::string)> reply, ConnectionId cid,
                         std::optional<::morph::session::RunOrigin> origin = std::nullopt) {
        bool refused = false;
        try {
            admitExecute(env, reply, cid, std::move(origin), refused);
        } catch (...) {
            // A check that refused and then had its reply throw is already counted.
            if (!refused) {
                ::morph::observe::detail::emitRefusal(::morph::observe::RefusalReason::admissionFailed);
            }
            throw;
        }
    }

    /// @brief Whether a job of @p action could run for the caller who starts it, asked as before each of its steps:
    ///        with neither token nor answers. On the server strand.
    /// @param caller The start's session, its principal the verified one.
    /// @param action The action it starts.
    /// @return Whether `authorizeJob` admits it.
    [[nodiscard]] bool mayBeJob(::morph::session::Context const& caller, ::morph::jobs::detail::ActionIds action) {
        ::morph::session::Context asJob;
        asJob.principal = caller.principal;
        asJob.locale = caller.locale;
        asJob.metadata = caller.metadata;
        return _authorizer->authorizeJob(asJob, action.modelType, action.actionType);
    }

    /// @brief Whether @p session may run an action; a `Start` is judged as the action it starts.
    /// @param session    The session, its principal the verified one.
    /// @param modelType  The model type id.
    /// @param actionType The action id.
    /// @return `IAuthorizer::authorize`'s answer.
    [[nodiscard]] bool authorizes(::morph::session::Context const& session, std::string_view modelType,
                                  std::string_view actionType) const {
        auto const judged = ::morph::jobs::detail::judgedAs(modelType, actionType);
        return _authorizer->authorize(session, judged.modelType, judged.actionType);
    }

    // Admission: one ordered gate sequence — limits, authorize, authenticate,
    // lookup, per-instance authorize, payload completeness, in-flight
    // reservation — whose *order* is the security contract itself (see
    // docs/spec/security.md), so it is deliberately not broken up. On the
    // server strand; the admitted run is posted to the model's strand. Sets
    // `refused` when a gate refuses the call.
    // NOLINTNEXTLINE(readability-function-cognitive-complexity)
    void admitExecute(::morph::wire::Envelope& env, std::function<void(std::string)>& reply, ConnectionId cid,
                      std::optional<::morph::session::RunOrigin> origin, bool& refused) {
        // The admission phase only, on the server strand: the run itself is
        // posted to the model's strand and zoned there, in startRemote.
        MORPH_ZONE("RemoteServer::dispatchExecute");
        MORPH_ZONE_TEXT(env.session.requestId);
        noteOwner("RemoteServer::admitExecute");
        auto reject = [&env, &reply, &refused](::morph::observe::RefusalReason reason, std::string_view message) {
            refused = true;
            ::morph::observe::detail::emitRefusal(reason);
            reply(::morph::wire::encode(::morph::wire::makeErr(std::string{message}, env.callId)));
        };
        // `dispatchEnvelope` refuses an execute envelope during shutdown before
        // anything else runs; this is the same gate for the callers that do not
        // come through it (`executeWithOrigin`), so no execute takes an
        // in-flight slot once the drain has begun.
        if (_shuttingDown) {
            reject(::morph::observe::RefusalReason::shuttingDown, "server shutting down");
            return;
        }
        // Authenticated and authorized together, once, on entry: one look at
        // the token answers both, so a token cannot pass one check and expire
        // before the other. The principal is compared with the connection's
        // baseline before any check below can refuse the call: an execute under
        // another principal, or under none, drops the connection's watches even
        // when it is refused, and before its own fan-out when it is not.
        auto const judged = ::morph::jobs::detail::judgedAs(env.modelType, env.actionType);
        auto admission = _authorizer->admit(env.session, judged.modelType, judged.actionType);
        std::string verified = admission.principal ? std::move(*admission.principal) : std::string{};
        compareWithBaseline(verified, cid);
        LimitPolicy const& limits = _config.limits;
        // Exact, not advisory: the count is this strand's own state, so nothing
        // can be admitted between this check and the increment below.
        if (limits.maxInFlightExecutes != 0 && _inFlight >= limits.maxInFlightExecutes) {
            reject(::morph::observe::RefusalReason::busy, "server busy");
            return;
        }
        if (!admission.allowed) {
            reject(::morph::observe::RefusalReason::unauthorized, ::morph::wire::kUnauthorizedMessage);
            return;
        }
        // Make the identity authoritative: the principal verified on entry
        // replaces the client's claim, so model code reading
        // session::current()->principal can trust it. When the authorizer
        // could not vouch for the caller it is empty, never the client's claim:
        // an authorize-only or allow-all authorizer, which never authenticates,
        // never presents an unverified principal to the model. See
        // docs/spec/security.md.
        env.session.principal = std::move(verified);
        if (::morph::jobs::detail::isStart(env.modelType, env.actionType) && !mayBeJob(env.session, judged)) {
            reject(::morph::observe::RefusalReason::unauthorized, ::morph::wire::kUnauthorizedMessage);
            return;
        }
        ::morph::exec::detail::ModelId const mid{env.modelId};
        // One lookup for the holder, its recorded owner and its hydration state
        // together: they are fields of one record.
        const auto* inst = _instances.find(mid);
        if (inst == nullptr) {
            // Answered in this task's turn: the server strand runs no handler,
            // so a lookup of a model that is gone never waits on a model that
            // is busy.
            reject(::morph::observe::RefusalReason::modelNotFound, "model not found");
            return;
        }
        std::shared_ptr<::morph::model::detail::IModelHolder> holder = inst->holder;
        std::shared_ptr<detail::HydrationState> hydration = inst->hydration;
        // Per-instance (row-level) authorization. `authorize` above only saw the
        // model *type*; this consults the optional ownership hook with the target
        // instance id and its recorded owner. The default hook allows all.
        // env.session carries the verified principal (stamped just above), so an
        // ownership authorizer compares the recorded owner against it.
        if (!_authorizer->authorizeInstance(env.session, env.modelType, env.actionType, mid.v, inst->owner)) {
            reject(::morph::observe::RefusalReason::unauthorized, ::morph::wire::kUnauthorizedMessage);
            return;
        }
        // The envelope's model and action type are the client's claim. The
        // pair must be registered, and for the type of this very instance:
        // a dispatch could not run anything else (the runner's holder cast
        // refuses another type), and refusing here keeps the claim out of
        // everything after admission -- the run's metric tags, its log fields,
        // its span -- so those only ever name registered types.
        auto const registration = _dispatcher.registration(env.modelType, env.actionType);
        if (!registration || registration->model != holder->type()) {
            reject(::morph::observe::RefusalReason::unknownAction,
                   "unknown action: " + env.modelType + "/" + env.actionType);
            return;
        }
        // Action-evolution policy gate (opt-in; see `PayloadCompleteness`).
        // After authorization — the diagnostic names the action's own field,
        // which is exactly what the `"schemas"` kind discloses and is therefore
        // owed the same gate — and before the in-flight slot is reserved, so a
        // payload that will not be dispatched never consumes one.
        if (_config.payloadCompleteness == PayloadCompleteness::RequireDeclaredFields) {
            const std::string missing = missingRequiredFields(env.modelType, env.actionType, env.body);
            if (!missing.empty()) {
                const std::string message = "payload missing required field(s): " + missing;
                reject(::morph::observe::RefusalReason::payloadIncomplete, message);
                return;
            }
        }
        // Reserve the in-flight slot. From here the call is answered exactly
        // once, through its `CallSettle`, by whichever of the model strand's
        // finish and the `executeTimeout` gets there first; that path posts the
        // matching `callFinished` back to this strand.
        _inFlight += 1;
        ::morph::observe::detail::emitMetric(::morph::observe::Metric::executeInFlight,
                                             static_cast<double>(_inFlight));
        detail::RunInstruments instruments;
        instruments.admitted();
        // The stop source a Task handler's token comes from. Requested by the
        // timeout alongside its reply, so a Task handler still suspended when
        // the caller is answered unwinds and leaves the action gate rather than
        // holding the model until its await completes; and by a `cancel` from
        // the caller that made the call. A call is cancellable only when its
        // handler is a Task, the one kind a stop reaches, and only on a
        // connection scope: an unscoped message has no connection to name the
        // call by, and callIds are the client's own, not unique across clients.
        bool const taskHandler = registration->async;
        bool const cancellable = taskHandler && cid != 0;
        std::shared_ptr<::core::async::StopSource> stopSource;
        if (_executeTimeouts || cancellable) {
            stopSource = std::make_shared<::core::async::StopSource>();
        }
        auto self = shared_from_this();
        // This frame's reply is its own copy: dispatchEnvelope's catch answers
        // through the original if this frame leaves by exception.
        auto settle = std::make_shared<CallSettle>(
            std::move(reply), CallTag{.cid = cid, .callId = env.callId, .stop = cancellable ? stopSource : nullptr});
        // Gives the slot back if this frame leaves by exception before the run
        // is handed to the model's strand: dispatchEnvelope's catch replies on
        // that path, so this only claims `finished` (making an armed timeout a
        // no-op) and decrements, here, on the strand.
        struct Reservation {
            RemoteServer& server;
            CallSettle& settle;
            bool handedOff = false;
            Reservation(RemoteServer& owner, CallSettle& call) : server{owner}, settle{call} {}
            Reservation(const Reservation&) = delete;
            Reservation& operator=(const Reservation&) = delete;
            Reservation(Reservation&&) = delete;
            Reservation& operator=(Reservation&&) = delete;
            // NOLINTNEXTLINE(bugprone-exception-escape): callFinished runs the server's drain bookkeeping on its owner; a failure there has no recovery in a destructor.
            ~Reservation() {
                if (!handedOff && !settle.finished.test_and_set()) {
                    server.callFinished(settle.tag);
                }
            }
        } reservation{*this, *settle};
        if (cancellable) {
            fileCancellable(settle->tag, env, inst->owner);
        }

        std::uint64_t const callId = env.callId;

        ::morph::async::detail::TimeoutScheduler::Handle timeoutHandle{};
        if (_executeTimeouts) {
            // Safe to fire after its own `cancel()`, which the model strand's
            // finish issues on both its success and its failure arm:
            // `TimeoutScheduler::cancel` stops a callback that has not started
            // but returns without waiting for one that already has. A timeout
            // callback already mid-flight when the dispatch finishes therefore
            // still answers through the same once-flag as `RemoteRun::complete`,
            // which drops it rather than double-answering the call.
            //
            // It holds the server weakly, as every other timer does: a reference
            // on the timeout thread would let a host's drop return with the
            // server alive and the pool destroyed while this posts to it.
            // `this` stays valid while it runs, because `~RemoteServer` ends
            // `_executeTimeouts` first, waiting for a callback still running.
            timeoutHandle = _executeTimeouts->schedule(
                limits.executeTimeout, [this, weak = weak_from_this(), settle, callId, stopSource]() mutable {
                    if (!settle->finished.test_and_set()) {
                        postFromTimer(weak, [tag = settle->tag](RemoteServer& server) { server.callFinished(tag); });
                        settle->answer(::morph::wire::encode(::morph::wire::makeErr("timeout", callId)));
                    }
                    stopSource->request_stop();
                });
        }

        RemoteRun run;
        run.self = self;
        run.env = std::move(env);
        // A throw from here on (the post's allocation) is answered by the
        // caller's catch from `env`. Its call fields are cleared, not left
        // moved-from, so that record has empty call fields by construction;
        // `callId`, a number, is still the call's. Copying the fields instead
        // would cost every successful call a copy of each.
        // NOLINTBEGIN(bugprone-use-after-move): clearing a moved-from string leaves it empty, as said above.
        env.session.requestId.clear();
        env.modelType.clear();
        env.actionType.clear();
        // NOLINTEND(bugprone-use-after-move)
        run.holder = std::move(holder);
        run.hydration = std::move(hydration);
        run.settle = std::move(settle);
        run.timeoutHandle = timeoutHandle;
        run.stopSource = std::move(stopSource);
        run.mid = mid;
        run.cid = cid;
        run.bodyForm = bodyFormOf(cid);
        run.origin = std::move(origin);
        run.sharedKey = inst->sharedKey;
        run.instruments = instruments;
        // Posted in this strand's order, which is the order `handle()` was
        // called in; the model's strand runs its tasks in the order they were
        // posted. That is the whole of per-model execute ordering.
        //
        // Through the instance's action gate: an action starts only once the one
        // before it has finished, which a Task handler does when its Task
        // completes rather than when the strand task that started it returns.
        if (taskHandler) {
            // A Task run is shared: its completion callback outlives the strand
            // task.
            auto shared = std::make_shared<RemoteRun>(std::move(run));
            _strands->post(mid,
                           [shared] { shared->holder->actionGate().enter([shared] { startTaskRemote(shared); }); });
        } else {
            // An ordinary run travels by value in the strand task, so an
            // execute costs the post's one allocation, as LocalBackend's does.
            // See `ActionGate::tryEnter`.
            _strands->post(mid, [run = std::move(run)]() mutable {
                auto& gate = run.holder->actionGate();
                if (gate.tryEnter()) {
                    startRemote(run);
                    return;
                }
                gate.enter([waiting = std::make_shared<RemoteRun>(std::move(run))] { startRemote(*waiting); });
            });
        }
        // The model strand's task now owns the settle, so the in-flight slot is
        // its responsibility rather than this frame's.
        reservation.handedOff = true;
    }

    /// @brief Returns the next opaque model id. On the server strand.
    ///
    /// Runs an internal monotonic counter through `detail::OpaqueIdGenerator`,
    /// so distinct calls never collide (the permutation is a bijection) but
    /// the returned values are not sequential. Skips the one counter value
    /// (if any) whose permutation is exactly `0` — `ModelId`'s reserved
    /// "unbound" sentinel (see `strand.hpp`) — which is possible in principle
    /// (the permutation is a bijection over the *entire* 64-bit domain, so
    /// exactly one input maps to `0`) but has probability 1-in-2^64 for a
    /// random key; guarded defensively rather than ever handed out.
    /// @return A freshly-generated, non-zero, opaque `ModelId`.
    [[nodiscard]] ::morph::exec::detail::ModelId nextOpaqueId() {
        for (;;) {
            if (uint64_t const opaque = _idGen.permute(++_nextId); opaque != 0) {
                return ::morph::exec::detail::ModelId{opaque};
            }
        }
    }

    /// Everything one dispatched execute carries from `dispatchExecute` to its
    /// reply. An ordinary handler's run is held by its model-strand task, or by
    /// the action gate's queue while it waits there; a Task handler's is
    /// shared, because its completion callback holds it too. Holding `self` is
    /// what keeps the server, and with it `_dispatcher`, alive until the reply
    /// is delivered.
    struct RemoteRun {
        std::shared_ptr<RemoteServer> self;
        ::morph::wire::Envelope env;
        std::shared_ptr<::morph::model::detail::IModelHolder> holder;
        std::shared_ptr<detail::HydrationState> hydration;
        /// Shared with the `executeTimeout`, whichever answers first.
        std::shared_ptr<CallSettle> settle;
        ::morph::async::detail::TimeoutScheduler::Handle timeoutHandle{};
        /// Null without an `executeTimeout`.
        std::shared_ptr<::core::async::StopSource> stopSource;
        ::morph::exec::detail::ModelId mid{};
        /// Connection the execute arrived on; `0` for unscoped.
        ConnectionId cid{0};
        /// The connection's body form when the call was admitted, read on the server strand; the reply is written
        /// in it from the model's strand, which may not read the server's state.
        ::morph::wire::BodyForm bodyForm{::morph::wire::BodyForm::Escaped};
        /// What the server says started it; empty for an execute from a transport.
        std::optional<::morph::session::RunOrigin> origin;
        /// The instance's directory key at admission; empty for a private instance.
        std::optional<detail::DirectoryKey> sharedKey;
        detail::RunInstruments instruments;

        /// Answers the call with @p msg unless the timeout already has. The
        /// decrement is posted before the reply goes out, so anything posted
        /// to the server strand by someone who has seen the reply runs after it.
        void complete(std::string msg) const {
            if (!settle->finished.test_and_set()) {
                self->_strand.postTask([server = self, tag = settle->tag] { server->callFinished(tag); });
                settle->answer(std::move(msg));
            }
        }
    };

    /// Runs an ordinary handler's execute once it holds its instance's action
    /// gate, on the strand, and replies.
    static void startRemote(RemoteRun& run) {
        MORPH_ZONE("RemoteServer::startRemote");
        MORPH_ZONE_TEXT(run.env.session.requestId);
        run.instruments.begin(run.env.session.requestId, run.env.modelType, run.env.actionType);
        std::string result;
        std::exception_ptr error;
        try {
            ::morph::session::detail::ScopedContext const scoped{run.env.session};
            ::morph::session::detail::ScopedOrigin const originScope{run.origin ? &*run.origin : nullptr};
            ::morph::table::TableRuntimeScope const tableScope{run.self->_tableRuntime};
            result = run.self->_dispatcher.dispatch(run.env.modelType, run.env.actionType, *run.holder, run.env.body);
        } catch (...) {
            error = std::current_exception();
        }
        finishRemote(run, std::move(result), error);
    }

    /// Starts a Task handler's execute once it holds its instance's action
    /// gate, on the strand. It replies when its Task completes.
    static void startTaskRemote(const std::shared_ptr<RemoteRun>& run) {
        MORPH_ZONE("RemoteServer::startTaskRemote");
        MORPH_ZONE_TEXT(run->env.session.requestId);
        run->instruments.begin(run->env.session.requestId, run->env.modelType, run->env.actionType);
        std::shared_ptr<::morph::exec::detail::TaskResumer> executor;
        try {
            ::morph::session::detail::ScopedContext const scoped{run->env.session};
            ::morph::session::detail::ScopedOrigin const originScope{run->origin ? &*run->origin : nullptr};
            ::morph::table::TableRuntimeScope const tableScope{run->self->_tableRuntime};
            auto const host = run->self->procedureHost();
            ::morph::procedure::detail::HostScope const hostScope{host};
            auto const& strands = run->self->_strands;
            executor =
                std::make_shared<::morph::exec::detail::TaskResumer>(strands, run->mid, run->env.session, run->origin);
            strands->enroll(run->mid, executor);
            auto token = run->stopSource ? run->stopSource->get_token() : ::core::async::StopToken{};
            run->self->_dispatcher.dispatchAsync(
                run->env.modelType, run->env.actionType, *run->holder, run->env.body, executor, std::move(token),
                [run, resumer = executor.get()](std::string result, std::exception_ptr error) {
                    // As on LocalBackend: a handler can end on another
                    // executor, and leaving the gate belongs on the strand.
                    // The strands are held here, not reached through the run:
                    // the finish may release the last reference to this server.
                    auto const held = run->self->_strands;
                    held->withdraw(run->mid, resumer);
                    held->runOnStrand(run->mid, [run, result = std::move(result), error = std::move(error)] {
                        finishRemote(*run, result, error);
                    });
                });
        } catch (...) {
            run->self->_strands->withdraw(run->mid, executor.get());
            finishRemote(*run, std::string{}, std::current_exception());
        }
    }

    /// Derives what an execute changed and posts it to `fanOut` on the server
    /// strand. On the model's strand, before the reply, so it runs whether or
    /// not the caller is still waiting for that reply.
    ///
    /// A failure here is logged and goes no further: the reply and the action
    /// gate's release still follow.
    /// @param run       The finished execute.
    /// @param result    Its result JSON; empty for a procedure that failed after its commit point began, whose
    ///                  declared records are then reported as whole types.
    /// @param procedure What the procedure the execute ran reports; empty for any other action.
    static void postChanges(RemoteRun const& run, std::string_view result,
                            std::optional<::morph::model::detail::ProcedureReport> const& procedure) {
        try {
            // The instance is built only for a `changesInstance` effect, so an action that declares none, or only
            // record effects, copies nothing of the run to ask.
            auto changes = ::morph::effects::detail::deriveChangesWith(
                ::morph::effects::detail::resolved(), run.env.actionType, result,
                [&run] {
                    return ::morph::effects::InstanceChange{
                        .modelType = run.env.modelType,
                        .instance = run.mid.v,
                        .primary = run.sharedKey ? run.sharedKey->second : std::string{}};
                },
                [&procedure](std::string_view model, ::morph::effects::Changes& into) {
                    if (!procedure) {
                        return;
                    }
                    for (auto const& acquired : procedure->acquired) {
                        if (acquired.modelType == model) {
                            ::morph::effects::detail::addInstanceChange(
                                into, ::morph::effects::InstanceChange{.modelType = acquired.modelType,
                                                                       .instance = acquired.instance,
                                                                       .primary = acquired.primary});
                        }
                    }
                });
            if (changes.empty()) {
                return;
            }
            // The execute's principal is the verified one by now (`dispatchExecute`).
            run.self->_strand.postTask([self = run.self, changes = std::move(changes), caller = run.cid,
                                        principal = run.env.session.principal]() mutable {
                self->fanOut(std::move(changes), caller, principal);
            });
        } catch (const std::exception& exc) {
            ::morph::log::logError(callFields(kLogFanOut, run.env), "[fanOut] changes of {} not derived: {}",
                                   run.env.actionType, exc.what());
        } catch (...) {
            ::morph::log::logError(callFields(kLogFanOut, run.env),
                                   "[fanOut] changes of {} not derived: unknown exception", run.env.actionType);
        }
    }

    /// Records a finished execute, replies, and leaves the action gate so the
    /// next execute on the instance can start. On the strand.
    static void finishRemote(RemoteRun& run, std::string result, const std::exception_ptr& error) {
        MORPH_ZONE("RemoteServer::finishRemote");
        MORPH_ZONE_TEXT(run.env.session.requestId);
        // Left on every exit, last: the metric sink and the reply below are host code, and a gate kept after a throw
        // would hold back every later execute on the instance.
        struct LeaveGate {
            ::morph::model::detail::ActionGate& gate;
            explicit LeaveGate(::morph::model::detail::ActionGate& held) : gate{held} {}
            LeaveGate(const LeaveGate&) = delete;
            LeaveGate& operator=(const LeaveGate&) = delete;
            LeaveGate(LeaveGate&&) = delete;
            LeaveGate& operator=(LeaveGate&&) = delete;
            // NOLINTNEXTLINE(bugprone-exception-escape): an action the gate starts must not throw, as `enter` says.
            ~LeaveGate() { gate.leave(); }
        } const leaveGate{run.holder->actionGate()};
        auto& self = *run.self;
        if (self._executeTimeouts) {
            self._executeTimeouts->cancel(run.timeoutHandle);
        }
        bool const succeeded = error == nullptr;
        // Settle hydration before `endSpan`, before the metrics and before
        // `complete` -- each hands control to host code that is free to attach
        // to this instance's key, and an attacher reaching the directory while
        // the outcome is known but unrecorded is handed an instance whose first
        // action has already failed. See shared_instances.md's Failure modes.
        //
        // An action that ran and only could not be recorded committed: its instance is hydrated and its changes go
        // out, while its caller still gets the failure. One refused before the model was called settles nothing.
        std::optional<std::string> const unrecorded = ::morph::model::detail::resultOfUnrecorded(error);
        bool const reachedModel = !run.holder->takeRefusedBeforeModel();
        if (run.hydration && reachedModel) {
            run.hydration->settle(succeeded || unrecorded.has_value());
        }
        // Before `complete`: whichever of this path and the timeout replies, the caller never sees the reply before
        // this dispatch's instrumentation is recorded.
        run.instruments.end(succeeded, run.env.modelType, run.env.actionType);
        // A procedure tells what it acquired once it has ended. One that failed after its commit point began may
        // have written, so its declared changes go out too, the records as whole types.
        auto const procedure = run.holder->takeProcedureReport();
        if (succeeded) {
            postChanges(run, result, procedure);
            run.complete(encodeResult(run, std::move(result)));
        } else {
            if (unrecorded) {
                postChanges(run, *unrecorded, procedure);
            } else if (procedure && !procedure->commit.empty()) {
                postChanges(run, std::string_view{}, procedure);
            }
            run.complete(
                ::morph::wire::encode(self.failureReply(error, run.env.callId, callFields(kLogError, run.env))));
        }
    }

    /// Encodes the `ok` reply of @p run, or an `err` with its `callId` when that reply would pass
    /// `wire::kMaxEnvelopeBytes`: a client drops its connection, and every other call on it, for a longer one.
    static std::string encodeResult(RemoteRun const& run, std::string result) {
        std::string encoded =
            ::morph::wire::encode(::morph::wire::makeOk(run.env.callId, std::move(result)), run.bodyForm);
        if (encoded.size() <= ::morph::wire::kMaxEnvelopeBytes) {
            return encoded;
        }
        ::morph::log::logError(callFields(kLogError, run.env),
                               "[execute] the reply of {} is {} bytes, past {}; not sent", run.env.actionType,
                               encoded.size(), ::morph::wire::kMaxEnvelopeBytes);
        return ::morph::wire::encode(
            ::morph::wire::makeErr("the action ran, but its result is too large to send", run.env.callId));
    }

    // The server strand. Declared before every member its tasks touch, and
    // closed first, in the destructor's body.
    ::morph::exec::OwnerStrand _strand;
    // One strand per model instance, shared with the Task handlers' resumers.
    // Never closed before its last owner goes: a suspended handler's driver
    // frame holds its `RemoteRun`, and with it this server.
    std::shared_ptr<::morph::exec::detail::ModelStrands> _strands;
    ::morph::model::detail::ActionDispatcher& _dispatcher;
    ::morph::model::detail::ModelRegistryFactory& _registry;
    std::shared_ptr<::morph::session::IAuthorizer> _authorizer;
    // Fixed at construction; read on the server strand and on model strands
    // without a lock because nothing writes it afterwards.
    ServerConfig const _config;
    // Arms `LimitPolicy::executeTimeout`; present only when one is configured.
    // Set at construction and reset only by the destructor, which runs once no
    // run holds the server, so a model strand's finish can cancel through it
    // without a lock. Its callbacks hold the server weakly; see `postFromTimer`.
    std::unique_ptr<::morph::async::detail::TimeoutScheduler> _executeTimeouts;
    // The server's one view cache, made from `ServerConfig::views`. Its type stays incomplete here.
    // The owner of a `resolve`'s completion: shared, so the work queued on `tableWork` keeps it alive.
    std::shared_ptr<::morph::exec::OwnerStrand> const _settle;
    std::shared_ptr<::morph::table::ViewCache> const _views;
    // What a table's action reads during a dispatch: `tableWork`, or the worker pool, the view cache, and the owner of
    // a `resolve`'s completion. Fixed at construction.
    ::morph::table::TableRuntime const _tableRuntime;
    // Made by the first Task handler that starts: it needs the server's own weak reference, which the constructor
    // cannot take.
    std::once_flag _procedureHostOnce;
    std::shared_ptr<ProcedureHost> _procedureHost;
    // The jobs' runner and its view of the server; null without `ServerConfig::jobs`. The runner's steps hold the
    // server, and the server holds the runner, so a step's end is what breaks the cycle.
    std::shared_ptr<JobHost> _jobHost;
    std::shared_ptr<::morph::jobs::detail::Runner> _jobs;
    std::atomic<bool> _jobsStarted{false};
    // Turns a count into the reference a redacted error reply carries: unique per server, and not guessable from
    // another reference. Fixed at construction; `permute` reads it from any thread.
    detail::OpaqueIdGenerator const _errorReferences;
    // References handed out so far. Atomic: the server strand and model strands draw from it at once.
    std::atomic<std::uint64_t> _errorCount{0};

    // ── Server-strand state: touched only in the server strand's tasks ──────
    // Every live instance, private and shared alike, plus the shared-instance
    // directory over them — holder, owner principal, attach count, directory key
    // and hydration state as one record per instance, and the same type
    // LocalBackend owns. `HydrationState` is the one part with synchronisation
    // of its own: it is settled from the model strand's finish, reached through
    // a `shared_ptr` captured at admission rather than by looking the instance
    // up again.
    detail::InstanceDirectory _instances;
    // Connection-scope bookkeeping (opt-in; see openConnection/closeConnection
    // and the scoped handle(msg, reply, cid) overload). The value is a *count*
    // per instance, not a set: one connection may attach the same shared
    // instance from two handlers, and closing the connection must release both
    // references or the instance leaks. A private instance always has a count
    // of exactly 1.
    std::unordered_map<ConnectionId, std::unordered_map<::morph::exec::detail::ModelId, std::size_t,
                                                        ::morph::exec::detail::ModelIdHash>>
        _connectionScopes;
    // The writer of each open connection that has one, set by
    // `setConnectionWriter` and dropped with the connection's scope.
    std::unordered_map<ConnectionId, ConnectionOutbox> _writers;
    // What services recorded about each open connection (`factsOf`), dropped
    // with the connection's scope.
    std::unordered_map<ConnectionId, ConnectionFacts> _facts;
    // The open connections whose `"hello"` exchange settled the raw body form
    // (`settleBodyForm`), dropped with the connection's scope.
    std::unordered_set<ConnectionId> _rawBodies;
    // Why the release of each open connection's client was refused (`judgeRelease`), dropped with the connection's
    // scope.
    std::unordered_map<ConnectionId, ::morph::model::ActionRefusal> _refusedReleases;
    // Handed to a service for a message with no open connection behind it;
    // reset before each such message.
    ConnectionFacts _throwawayFacts;
    // What each open connection watches, filled by `watch`/`unwatch` and
    // dropped with the connection's scope or on a failed write.
    detail::WatchTable _watches;
    // The verified principal of the first stamped envelope on each open
    // connection, which a later one under another principal replaces after
    // dropping the connection's watches (`compareWithBaseline`). Dropped
    // with the connection's scope.
    std::unordered_map<ConnectionId, std::string> _principalBaselines;
    /// Names one cancellable call: the connection it arrived on and the
    /// `callId` its client chose.
    struct CancelKey {
        ConnectionId cid{0};
        std::uint64_t callId{0};
        bool operator==(const CancelKey&) const = default;
    };
    struct CancelKeyHash {
        std::size_t operator()(const CancelKey& key) const noexcept {
            // Golden-ratio multiply spreads the connection id before the mix,
            // so two connections' runs of small callIds do not collide.
            constexpr std::uint64_t kSpread = 0x9E3779B97F4A7C15ULL;
            return std::hash<std::uint64_t>{}((key.cid * kSpread) ^ key.callId);
        }
    };
    /// What a cancel is judged against: the facts the execute was admitted on.
    struct CancelTarget {
        std::shared_ptr<::core::async::StopSource> stop;
        std::string principal;
        std::string modelType;
        std::string actionType;
        std::uint64_t modelId{0};
        std::string owner;
    };
    // Admitted Task executes on a connection scope that have not replied yet,
    // filed by `fileCancellable` and withdrawn by `callFinished` or the cancel
    // that stops them.
    std::unordered_map<CancelKey, CancelTarget, CancelKeyHash> _cancellable;
    /// Whether the services have been handed this server. On the server strand.
    bool _servicesBound{false};
    std::uint64_t _nextId{0};
    detail::OpaqueIdGenerator _idGen;
    // Admitted executes whose reply has not been sent: incremented at
    // admission, decremented by `executeFinished`, which each reply posts here.
    // What `maxInFlightExecutes` gates, `health()` reports, the
    // `executeInFlight` metric carries and `drainedWithin()` waits on.
    std::size_t _inFlight{0};
    // Set by beginShutdown() and never cleared.
    bool _shuttingDown{false};
    // `health()`'s `ready`; cleared by beginShutdown() and never set again.
    bool _ready{true};
    /// One `drainedWithin()` call still waiting for the in-flight count to reach zero.
    struct DrainWaiter {
        std::uint64_t id;
        DrainPromise promise;
        ::morph::async::detail::TimeoutScheduler::Handle timer;
    };
    std::vector<DrainWaiter> _drainWaiters;
    std::uint64_t _nextDrainWaiter{0};
    // Arms drain deadlines, coalescing windows and clock rechecks; created by the first that needs one, through
    // `strandTimer()`. Its callbacks only post back to the strand, through postFromTimer, and `stopTimers()` and the
    // destructor end it. Written on the strand under `_timerMutex`, which `stopTimers()` reads it under.
    std::unique_ptr<::morph::async::detail::TimeoutScheduler> _strandTimer;
    // Guards the creation of `_strandTimer` and `_timersStopped` against `stopTimers()` on another thread.
    std::mutex _timerMutex;
    // The timers of the procedures' waits. Made with the server, so `stopTimers()` finds them from any thread; shared
    // with the procedures' host, which a running procedure holds.
    std::shared_ptr<::morph::procedure::detail::LazyTimeouts> const _procedureTimeouts =
        std::make_shared<::morph::procedure::detail::LazyTimeouts>();
    // Set by `stopTimers()` and never cleared: a `_strandTimer` made afterwards is made stopped.
    bool _timersStopped{false};
    // Numbers each coalescing window, so a window's late close cannot send a
    // queue a later window holds.
    std::uint64_t _nextWindow{0};
    // The reporters of time-derived facts; filled by the first envelope handled.
    std::vector<TimeFact> _timeFacts;
    // The attached change observers, told of every execute's and time fact's changes.
    std::vector<std::shared_ptr<::morph::effects::IChangeObserver>> _observers;
    bool _timeFactsStarted{false};

    // Drawn off the strand by openConnection(), which answers at once.
    std::atomic<uint64_t> _nextConnectionId{0};
};

/// @brief `IBackend` adapter that routes all calls through a `RemoteServer` as
///        wire `Envelope` messages.
///
/// Used for testing, and by a host that runs its models in the same process: it is an `IEnvelopeTransport`, so the UI
/// and chat services are reachable through it without a socket.
/// Control envelopes (`bindModel`, `registerModel`, `deregisterModel`, ...) are
/// processed through `RemoteServer::handleInline`, which answers before it
/// returns, so a bind settles inside the call. `execute()` is asynchronous: it
/// sends the message through `RemoteServer::handle` and resolves the returned
/// `Completion` when the reply arrives.
///
/// Its pending list and session belong to the caller's owner (`setOwner`) and
/// are touched only there, without a lock; the server's reply callback touches
/// only the completion it settles.
///
/// A backend scoped to a connection also receives the server's events for it
/// (`setEventHandler`): it registers a `ConnectionWriter` whose `write` hands
/// each envelope to the handler, in the order the server posted them, with a
/// `backlog` that always reads `0` -- an in-process hand-off holds nothing
/// back, so the server never withholds an event or owes a `resync`.
class SimulatedRemoteBackend : public detail::IBackend, public IEnvelopeTransport {
public:
    /// @brief Constructs the backend targeting @p server, unscoped.
    ///
    /// Every `register`/`deregister`/`attach`/`assign`/`instances` call this
    /// backend makes uses `ConnectionId{0}` — the server's "unscoped" sentinel
    /// (`backend.md`, "Connection scopes"). Use the `ConnectionId` constructor
    /// below to give this backend its own scope instead, so tests can
    /// exercise connection-scoped state (rate limiting, connection-drop
    /// recovery, shared-instance attach/detach across connections)
    /// deterministically without a real socket.
    /// @param server The `RemoteServer` instance to forward calls to. Borrowed,
    ///               not owned: it must outlive this backend — a backend holding
    ///               a `RemoteServer&` that has been destroyed is a
    ///               use-after-free on every call (see
    ///               `docs/spec/concurrency_and_lifetimes.md`, "Destruction
    ///               ordering").
    explicit SimulatedRemoteBackend(RemoteServer& server MORPH_LIFETIMEBOUND) : _server{server} {}

    /// @brief Constructs the backend targeting @p server, scoped to @p cid.
    ///
    /// @p cid must have been obtained from `server.openConnection()` — the
    /// same connection-scope mechanism `QtWebSocketServer`/`morph::net::SocketServer`
    /// use for a real transport, made available for in-process simulation. Every
    /// `register`/`attach`/`assign`/`instances` call this backend makes is
    /// attributed to @p cid's scope (via the three-argument `RemoteServer::handle`/
    /// `handleInline` overloads), so a `deregisterModel`/destructor-driven
    /// `closeConnection` reclaims exactly what this backend registered — the
    /// same reclamation guarantee a dropped socket gives a real client.
    ///
    /// The backend does **not** call `closeConnection` itself on destruction:
    /// unlike a real transport, there is no single well-defined "this
    /// connection is gone" moment to hook here (the caller may want to keep
    /// the scope open past this object's lifetime, e.g. to construct a
    /// second `SimulatedRemoteBackend` against the same scope). Call
    /// `closeConnection(cid)` explicitly, or destroy `server` itself, when
    /// the simulated connection should be reclaimed.
    /// @param server The `RemoteServer` instance to forward calls to. Borrowed,
    ///               on the same terms as the constructor above.
    ///
    /// The backend also becomes @p cid's event receiver: it gives the server a
    /// `ConnectionWriter` for @p cid, replacing any writer the connection had,
    /// so a second backend on the same scope takes the events over.
    /// @param cid    Connection scope, as returned by `server.openConnection()`.
    SimulatedRemoteBackend(RemoteServer& server MORPH_LIFETIMEBOUND, ConnectionId cid)
        : _server{server}, _cid{cid}, _inbox{std::make_shared<EventInbox>()} {
        if (_cid == 0) {
            return;
        }
        _server.setConnectionWriter(
            _cid, ConnectionWriter{.write = [inbox = _inbox](std::string const& frame) { inbox->receive(frame); },
                                   .backlog = [] { return std::size_t{0}; }});
    }

    /// @brief Stops delivering events: the server may still post to the
    ///        connection, and those envelopes are dropped.
    ~SimulatedRemoteBackend() override {
        if (_inbox) {
            _inbox->set(nullptr, nullptr);
        }
    }

    SimulatedRemoteBackend(const SimulatedRemoteBackend&) = delete;
    SimulatedRemoteBackend& operator=(const SimulatedRemoteBackend&) = delete;
    SimulatedRemoteBackend(SimulatedRemoteBackend&&) = delete;
    SimulatedRemoteBackend& operator=(SimulatedRemoteBackend&&) = delete;

    /// @brief Registers the model type on the server and returns its assigned id.
    ///
    /// Processed through `RemoteServer::handleInline`, which answers before it
    /// returns. The @p factory argument is ignored — model construction is
    /// delegated to the server's `ModelRegistryFactory`.
    ///
    /// @param typeId String type-id sent in the `register` message.
    /// @return `ModelId` assigned by the server.
    /// @throws std::runtime_error if the server replies with an error.
    ::morph::exec::detail::ModelId registerModel(
        const std::string& typeId,
        std::function<std::unique_ptr<::morph::model::detail::IModelHolder>()> /*factory*/) override {
        return registerModelWithContext(typeId, {}, {});
    }

    /// @brief Registers the model type on the server, carrying @p contextKey across
    ///        the wire so the server's `RemoteServer::LogProvider` (if configured)
    ///        can attach an action log to the instance it creates.
    ///
    /// @p factory is still ignored — model construction is delegated to the
    /// server's `ModelRegistryFactory`, same as `registerModel()`.
    /// @param typeId     String type-id sent in the `register` message.
    /// @param contextKey Stable identity of the new instance; empty if none.
    /// @return `ModelId` assigned by the server.
    /// @throws std::runtime_error if the server replies with an error.
    ::morph::exec::detail::ModelId registerModelWithContext(
        const std::string& typeId, std::function<std::unique_ptr<::morph::model::detail::IModelHolder>()> /*factory*/,
        std::string_view contextKey) override {
        note("SimulatedRemoteBackend::registerModelWithContext");
        auto env = ::morph::wire::makeRegister(typeId, std::string{contextKey});
        env.session = _session;
        auto reply = ::morph::wire::decode(_server.handleInline(::morph::wire::encode(env), _cid));
        if (reply.kind == "ok") {
            return ::morph::exec::detail::ModelId{reply.modelId};
        }
        std::rethrow_exception(::morph::wire::controlFailure("register", reply));
    }

    /// @brief Acquires an instance on the server for @p request and settles
    ///        the returned `Completion` before returning.
    ///
    /// Each shape of `BindRequest` is one envelope, processed through
    /// `RemoteServer::handleInline` on the calling thread: a private
    /// `register`, a shared `register` (register-or-attach), or an `attach`
    /// that re-points from `current` in one request, so a re-pointing client
    /// cannot lose its slot to `LimitPolicy::maxLiveModels` between releasing
    /// the old instance and acquiring the new one. An empty `primary` with a
    /// live `current` releases it first and binds a private instance.
    /// @param request Owning bind request; moved from.
    /// @param cbExec  Executor the continuation is delivered on. Borrowed: it
    ///                must outlive the returned `Completion`.
    /// @return A settled `Completion`: the bound id, or the server's refusal as
    ///         a `std::runtime_error`.
    ::morph::async::Completion<::morph::exec::detail::ModelId> bindModel(detail::BindRequest request,
                                                                         ::morph::exec::IExecutor& cbExec) override {
        note("SimulatedRemoteBackend::bindModel");
        auto [completion, promise] =
            ::morph::async::Completion<::morph::exec::detail::ModelId>::makeSettleable(&cbExec);
        try {
            promise.resolve(bindNow(request));
        } catch (...) {
            promise.reject(std::current_exception());
        }
        return std::move(completion);
    }

    /// @brief Records the owner every verb is called from.
    /// @param owner The caller's owner.
    void setOwner(const ::morph::exec::detail::OwnerAffinity& owner) override { _affinity.emplace(owner); }

    /// @brief Files a live server-side instance under @p primary.
    /// @param mid     Live instance to promote.
    /// @param typeId  Model type id.
    /// @param primary Canonical string encoding of the key to file it under.
    /// @throws std::exception the server's refusal, as `wire::controlFailure` builds it: an unauthorized caller, or an
    ///         instance of another type than the key's. The cases the server declines as no-ops answer `ok` and do
    ///         not throw.
    void assignPrimary(::morph::exec::detail::ModelId mid, const std::string& typeId,
                       std::string_view primary) override {
        note("SimulatedRemoteBackend::assignPrimary");
        if (primary.empty() || mid.v == 0U) {
            return;
        }
        auto env = ::morph::wire::makeAssign(typeId, std::string{primary}, mid.v);
        env.session = _session;
        // The server answers `ok` for every no-op case; anything else is a refusal, and a refused promotion filed
        // nothing, so the caller must not take the key as held.
        auto reply = ::morph::wire::decode(_server.handleInline(::morph::wire::encode(env), _cid));
        if (reply.kind != "ok") {
            std::rethrow_exception(::morph::wire::controlFailure("assign", reply));
        }
    }

    /// @brief Asks the server for the live shared primary keys of @p typeId.
    /// @param typeId String type-id to enumerate.
    /// @return Canonical key strings of the live shared instances.
    /// @throws std::runtime_error if the server replies with an error.
    std::vector<std::string> listInstances(const std::string& typeId) override {
        note("SimulatedRemoteBackend::listInstances");
        auto env = ::morph::wire::makeInstances(typeId);
        env.session = _session;
        auto reply = ::morph::wire::decode(_server.handleInline(::morph::wire::encode(env), _cid));
        if (reply.kind != "ok") {
            std::rethrow_exception(::morph::wire::controlFailure("instances", reply));
        }
        std::vector<std::string> keys;
        // Not covered by this file's own test suite: `_server` here is always
        // the same in-process `RemoteServer` this backend was constructed
        // against, and `handleInstances` (this file, above) only ever builds
        // `reply.body` via `morph::json::write` of a `std::vector<std::string>`
        // populated straight from the instance directory's own keys -- themselves
        // `env.primary` values that already round-tripped through a
        // successful envelope decode, so they are valid UTF-8 by
        // construction. There is no path through `SimulatedRemoteBackend` +
        // `RemoteServer` that hands this call a syntactically malformed
        // body, so this branch cannot be forced without directly fabricating
        // a fake "ok" reply -- not a real scenario for this backend. The
        // identical decode-failure shape is genuinely reachable (and
        // covered separately) on a backend that talks to an actual external
        // peer -- see `QtWebSocketBackend::listInstances`
        // (qt_websocket_backend.hpp) and `socket_backend.hpp`'s own
        // equivalent, both of which face a real wire and a peer this
        // process does not control.
        if (auto errCode = glz::read_json(keys, reply.body)) {
            throw std::runtime_error("instances decode failed: " + glz::format_error(errCode, reply.body));
        }
        return keys;
    }

    /// @brief Deregisters the model on the server. Processed inline.
    ///
    /// Carries this backend's own `ConnectionId`, so a shared instance's
    /// attach count is decremented against *this* backend's scope entry —
    /// never a different connection's — exactly as a real transport's
    /// `deregister` does (`backend.md`, "Connection scopes").
    /// @param mid Id of the model to deregister.
    void deregisterModel(::morph::exec::detail::ModelId mid) override {
        note("SimulatedRemoteBackend::deregisterModel");
        auto env = ::morph::wire::makeDeregister(mid.v);
        env.session = _session;
        (void)_server.handleInline(::morph::wire::encode(env), _cid);
    }

    /// @brief Sends a `"hello"` envelope to the server and classifies its reply.
    ///
    /// Processed inline on the calling thread via `RemoteServer::handleInline`,
    /// same as `registerModel`/`deregisterModel`. Intended to be called once,
    /// typically right after construction and before any
    /// `registerModel`/`execute` call — nothing enforces that ordering.
    ///
    /// @return `Negotiated` if the server accepted `kProtocolVersion`;
    ///         `LegacyPeer` if the server does not understand `"hello"` (an
    ///         un-upgraded `RemoteServer`).
    /// @param release What the client states of its release and accepts of the server's; null for nothing.
    /// @throws std::runtime_error if the server explicitly rejects the version
    ///         (e.g. `"protocol version unsupported"`).
    /// @throws ::morph::model::ActionRefusal if the server refuses the client's release, which it then does for every
    ///         later call too, or @p release refuses the server's.
    ::morph::wire::ProtocolNegotiationResult negotiateProtocolVersion(
        const ::morph::release::Agreement* release = nullptr) {
        auto reply = ::morph::wire::decode(_server.handleInline(
            ::morph::wire::encode(::morph::wire::makeHello(::morph::wire::kProtocolVersion, {}, release)), _cid));
        auto const result = ::morph::wire::interpretHelloReply(reply);
        if (release != nullptr) {
            if (auto refused = ::morph::wire::judgeServer(*release, reply)) {
                throw ::morph::model::ActionRefusal{*refused};
            }
        }
        return result;
    }

    /// @brief Fetches the server's `{actionType: schema}` document for @p typeId.
    ///
    /// Sends a `"schemas"` envelope over the same synchronous control path as
    /// `registerModel`/`negotiateProtocolVersion` (`handleInline`), carrying
    /// the current session so an authorizing server can refuse. Opt-in in the
    /// same sense `negotiateProtocolVersion()` is: nothing calls it for you.
    ///
    /// The document is what a client that is **not** linked against the
    /// model's C++ needs — each action's properties, `required` array, form
    /// metadata, and its `x-payloadFingerprint`/`x-payloadShape`. A client
    /// that *is* linked against it can compare that fingerprint against its
    /// own `morph::model::payloadFingerprint<A>()` to detect a build skew.
    ///
    /// @param typeId Model type id to describe.
    /// @return The raw `{actionType: schema}` JSON document.
    /// @throws std::runtime_error if the server replies `err` (e.g.
    ///         `"unauthorized"`, or `"unknown envelope kind: schemas"` from a
    ///         server predating this kind).
    [[nodiscard]] std::string fetchActionSchemas(std::string typeId) {
        auto env = ::morph::wire::makeSchemas(std::move(typeId));
        env.session = _session;
        auto reply = ::morph::wire::decode(_server.handleInline(::morph::wire::encode(env)));
        if (reply.kind != "ok") {
            throw std::runtime_error("schemas request failed: " +
                                     (reply.message.empty() ? std::string{"malformed reply"} : reply.message));
        }
        return reply.body;
    }

    /// @brief Serialises the action, sends it to the server, and returns a `Completion`.
    ///
    /// The `Completion` resolves when the server's reply is received and
    /// deserialized. Callbacks are posted via @p cbExec. The session attached to
    /// the call (via `Bridge::setDefaultSession()` or the per-call API) is
    /// serialised into the envelope.
    ///
    /// @param mid    Target model id on the server.
    /// @param call   Bundled action; `serializeAction` and `deserializeResult` are used.
    /// @param cbExec Executor for delivering the completion callbacks.
    /// @return Completion that resolves with the deserialized result or an error.
    ::morph::async::Completion<std::shared_ptr<void>> execute(::morph::exec::detail::ModelId mid,
                                                              detail::ActionCall call,
                                                              ::morph::exec::IExecutor* cbExec) override {
        note("SimulatedRemoteBackend::execute");
        auto state = std::make_shared<::morph::async::detail::CompletionState<std::shared_ptr<void>>>();
        ::morph::async::Completion<std::shared_ptr<void>> comp{state, cbExec};
        trackPending(state);

        ::morph::wire::Envelope env;
        env.kind = "execute";
        env.modelId = mid.v;
        env.modelType = call.modelTypeId;
        env.actionType = call.actionTypeId;
        env.body = call.serializeBody();
        env.session = detail::sessionOf(call.session);
        auto deser = std::move(call.deserializeResult);

        _server.handle(
            ::morph::wire::encode(env),
            [state, deser = std::move(deser)](const std::string& replyJson) mutable {
                try {
                    // The step every client backend shares; this one names an
                    // empty failure message "malformed reply".
                    detail::settleExecuteReply(*state, deser, ::morph::wire::decode(replyJson), "malformed reply");
                } catch (...) {
                    state->setException(std::current_exception());
                }
            },
            _cid);
        return comp;
    }

    /// @brief Sends one request envelope of a kind the other verbs do not build (`IEnvelopeTransport::request`)
    ///        through the server, on this backend's connection scope, and settles with its reply.
    ///
    /// The server sees the same connection this backend's events arrive on, so a service that negotiates events or
    /// names a connection in a reply reaches the right one. The envelope keeps the session it carries; only its
    /// `callId` is replaced. `cancelPending` rejects the request while it is unanswered.
    /// @param envelope The request; its `callId` is replaced.
    /// @param cbExec   Executor the answer is delivered on. Borrowed: it must outlive the returned `Completion`.
    /// @return A `Completion` resolved with the reply envelope, `ok` or `err`; rejected when the reply is not a
    ///         decodable envelope or the request is cancelled.
    ::morph::async::Completion<::morph::wire::Envelope> request(::morph::wire::Envelope envelope,
                                                                ::morph::exec::IExecutor& cbExec) override {
        note("SimulatedRemoteBackend::request");
        auto state = std::make_shared<::morph::async::detail::CompletionState<::morph::wire::Envelope>>();
        ::morph::async::Completion<::morph::wire::Envelope> comp{state, &cbExec};
        std::erase_if(_pendingRequests, [](const auto& weak) { return weak.expired(); });
        _pendingRequests.emplace_back(state);
        envelope.callId = ++_requestCallId;
        _server.handle(
            ::morph::wire::encode(envelope),
            [state](const std::string& replyJson) {
                try {
                    state->setValue(::morph::wire::decode(replyJson));
                } catch (...) {
                    state->setException(std::current_exception());
                }
            },
            _cid);
        return comp;
    }

    /// @brief No-op — models live in `RemoteServer`, not locally.
    void notifyBackendChanged() override {}

    /// @brief Resolves every still-pending completion this backend produced with @p exc.
    /// @param exc Exception delivered to every pending completion's error sink.
    void cancelPending(const std::exception_ptr& exc) override {
        note("SimulatedRemoteBackend::cancelPending");
        auto snapshot = std::exchange(_pending, {});
        for (auto& weak : snapshot) {
            if (auto state = weak.lock()) {
                state->setException(exc);
            }
        }
        for (auto& weak : std::exchange(_pendingRequests, {})) {
            if (auto state = weak.lock()) {
                state->setException(exc);
            }
        }
    }

    /// @brief Installs the handler each server-initiated event is posted to.
    ///        See `IBackend::setEventHandler`.
    ///
    /// Only a backend scoped to a connection (the `ConnectionId` constructor)
    /// receives events; an unscoped one has no connection to post to. Events
    /// are posted to @p exec in the order the server posted them. An `event`
    /// envelope is recognised by its kind, so it never settles a call.
    /// @param handler Callable posted to @p exec once per event. Pass
    ///                `nullptr` to clear.
    /// @param exec    Executor the handler is posted to. Borrowed: it must
    ///                outlive the installation. May be null only when
    ///                @p handler is.
    void setEventHandler(std::function<void(::morph::wire::EventBody)> handler,
                         ::morph::exec::IExecutor* exec) override {
        if (_inbox) {
            _inbox->set(std::move(handler), exec);
        }
    }

    /// @brief Installs the session stamped onto every control envelope this
    ///        backend subsequently builds (`register`, `registerShared`,
    ///        `attach`, `assign`, `deregister`). See `IBackend::setSession`.
    /// @param session Session to stamp; typically pushed by `Bridge::setDefaultSession()`.
    void setSession(::morph::session::Context session) override {
        note("SimulatedRemoteBackend::setSession");
        _session = std::move(session);
    }

private:
    /// @brief The event handler and the entry point the connection's writer
    ///        calls, shared with that writer so the server can outlive the backend.
    ///
    /// The writer runs on the server strand and `setEventHandler` on the backend's owner, so both sit behind a mutex,
    /// held across the post: once a replaced handler's `set` returns, its executor is not touched again. Recursive,
    /// because an inline executor runs the handler in the post, and a handler may replace itself.
    struct EventInbox {
        /// @brief Replaces the handler and its executor.
        /// @param next   New handler; empty clears it.
        /// @param target Executor it is posted to.
        void set(std::function<void(::morph::wire::EventBody)> next, ::morph::exec::IExecutor* target) {
            std::scoped_lock const lock{mutex};
            handler =
                next ? std::make_shared<std::function<void(::morph::wire::EventBody)>>(std::move(next)) : nullptr;
            exec = target;
        }

        /// @brief Decodes one envelope the server wrote and posts an event to the handler.
        /// @param frame The encoded envelope. Anything that is not a well-formed event is dropped.
        void receive(const std::string& frame) {
            // By kind: an event's `callId` is not a reply's.
            static_cast<void>(detail::routeEvent(::morph::wire::decode(frame), [&](::morph::wire::EventBody event) {
                std::scoped_lock const lock{mutex};
                if (handler && exec != nullptr) {
                    exec->post(
                        [current = handler, event = std::move(event)]() mutable { (*current)(std::move(event)); });
                }
            }));
        }

        std::recursive_mutex mutex;
        std::shared_ptr<std::function<void(::morph::wire::EventBody)>> handler;
        ::morph::exec::IExecutor* exec = nullptr;
    };

    /// @brief Checks, in a debug build, that the caller is on the owner the
    ///        backend was given. Nothing to check before `setOwner`.
    /// @param site Name of the calling body.
    void note(char const* site) const noexcept {
        if (_affinity) {
            _affinity->note(site);
        }
    }

    /// @brief `bindModel`'s body: one control envelope per request shape.
    /// @param request The bind request.
    /// @return The bound id.
    /// @throws std::runtime_error if the server replies with an error.
    ::morph::exec::detail::ModelId bindNow(const detail::BindRequest& request) {
        if (request.primary.empty()) {
            if (request.current.v != 0U) {
                deregisterModel(request.current);
            }
            return registerModelWithContext(request.typeId, {}, request.contextKey);
        }
        auto env =
            request.current.v == 0U
                ? ::morph::wire::makeRegisterShared(request.typeId, request.primary, request.contextKey)
                : ::morph::wire::makeAttach(request.typeId, request.primary, request.current.v, request.contextKey);
        env.session = _session;
        auto reply = ::morph::wire::decode(_server.handleInline(::morph::wire::encode(env), _cid));
        if (reply.kind == "ok") {
            return ::morph::exec::detail::ModelId{reply.modelId};
        }
        std::rethrow_exception(::morph::wire::controlFailure(request.current.v == 0U ? "register" : "attach", reply));
    }

    void trackPending(const std::shared_ptr<::morph::async::detail::CompletionState<std::shared_ptr<void>>>& state) {
        std::erase_if(_pending, [](const auto& weak) { return weak.expired(); });
        _pending.emplace_back(state);
    }

    RemoteServer& _server;
    // 0 = unscoped (the default constructor's behavior); non-zero when
    // constructed with a ConnectionId from server.openConnection(). Threaded
    // through every handle()/handleInline() call this backend makes.
    ConnectionId _cid{0};
    // Null for an unscoped backend, which has no connection to receive on.
    std::shared_ptr<EventInbox> _inbox;
    // The owner every verb is called from, once `setOwner` has named it. The
    // two fields below are touched only there.
    std::optional<::morph::exec::detail::OwnerAffinity> _affinity;
    std::vector<std::weak_ptr<::morph::async::detail::CompletionState<std::shared_ptr<void>>>> _pending;
    std::vector<std::weak_ptr<::morph::async::detail::CompletionState<::morph::wire::Envelope>>> _pendingRequests;
    std::uint64_t _requestCallId{0};
    ::morph::session::Context _session;
};

}  // namespace morph::backend
