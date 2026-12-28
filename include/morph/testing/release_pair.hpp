// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <memory>
#include <optional>
#include <utility>

#include "../core/action_refusal.hpp"
#include "../core/executor.hpp"
#include "../core/registry.hpp"
#include "../core/release.hpp"
#include "../core/remote.hpp"

/// @file
/// @brief `morph::testing::connectReleases`: whether a client and a server of two given releases may talk.

namespace morph::testing {

/// @brief Starts a server and connects a client to it, each with the release and the policy given, and says how the
///        connect ended. The exchange is the one a real connection makes, over a server with no models.
/// @param client What the client states and accepts; none for a client that states nothing, as a build older than
///               the statement does.
/// @param server What the server states and accepts; none for a server that states nothing.
/// @return Nothing when the two may talk, else the refusal the client is given.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): the client, then the server, as every call names them.
[[nodiscard]] inline std::optional<::morph::model::ActionRefusal> connectReleases(
    std::optional<::morph::release::Agreement> client, std::optional<::morph::release::Agreement> server) {
    // NOLINTEND(bugprone-easily-swappable-parameters)
    ::morph::exec::ThreadPoolExecutor worker{1};
    ::morph::model::detail::ModelRegistryFactory registry;
    ::morph::model::detail::ActionDispatcher dispatcher;
    ::morph::backend::ServerConfig config;
    config.release = std::move(server);
    auto const served =
        std::make_shared<::morph::backend::RemoteServer>(worker, std::move(config), dispatcher, registry);
    ::morph::backend::SimulatedRemoteBackend connection{*served};
    try {
        static_cast<void>(connection.negotiateProtocolVersion(client ? &*client : nullptr));
    } catch (::morph::model::ActionRefusal const& refusal) {
        return refusal;
    }
    return std::nullopt;
}

}  // namespace morph::testing
