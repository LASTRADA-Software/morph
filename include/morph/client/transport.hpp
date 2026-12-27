// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <memory>
#include <optional>
#include <string>

#include "../core/backend.hpp"
#include "../core/envelope_transport.hpp"
#include "../core/release.hpp"
#include "../ui/frontend.hpp"

/// @file
/// @brief The transport a remote client connects with, chosen by the frontend it runs under (spec 4 §3).
///
/// Specified in `docs/spec/client/client.md`.

namespace morph::client {

/// @brief A connection to a server: the bridge's backend and its request verb, which are one object.
struct RemoteTransport {
    /// @brief The backend.
    std::unique_ptr<backend::detail::IBackend> backend;
    /// @brief The same object's `IEnvelopeTransport`; owned by `backend`.
    backend::IEnvelopeTransport* requests = nullptr;
};

/// @brief Connects to @p url with the transport the frontend calls for: a `SocketBackend` on the context's I/O loop
///        when it has one (the terminal frontend), a `QtWebSocketBackend` otherwise (Qt Quick).
/// @param context The running frontend's context.
/// @param url     `ws://host:port`.
/// @param release The application release the client states, and the server releases it accepts; none for neither.
/// @return The transport, connecting; or why there is none: the transport the frontend needs is not built, or the
///         URL is refused.
[[nodiscard]] std::expected<RemoteTransport, std::string> makeTransport(
    ui::AppContext& context, std::string const& url, std::optional<release::Agreement> release = std::nullopt);

namespace detail {

/// @brief A `SocketBackend` on @p context's loop; defined only where `morph::net` is built.
/// @param context The context; its loop must not be null.
/// @param url     The server.
/// @param release As `makeTransport` takes it.
/// @return The transport, or why the URL is refused.
[[nodiscard]] std::expected<RemoteTransport, std::string> socketTransport(ui::AppContext& context,
                                                                          std::string const& url,
                                                                          std::optional<release::Agreement> release);

/// @brief A `SocketBackend` on a loop of its own, for a process with no frontend (an MCP server); defined only where
///        `morph::net` is built.
/// @param url             `ws://host:port`.
/// @param retryFirstConnect Whether to keep retrying when the first connect is refused, so the process may start
///                        before its server.
/// @return The transport, or why the URL is refused.
[[nodiscard]] std::expected<RemoteTransport, std::string> socketTransport(std::string const& url,
                                                                          bool retryFirstConnect);

/// @brief A `QtWebSocketBackend`; defined only where `morph::qt` is built.
/// @param url     The server.
/// @param release As `makeTransport` takes it.
/// @return The transport, or why the URL is refused.
[[nodiscard]] std::expected<RemoteTransport, std::string> qtTransport(std::string const& url,
                                                                      std::optional<release::Agreement> release);

}  // namespace detail

}  // namespace morph::client
