// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <memory>
#include <morph/core/remote.hpp>
#include <thread>

/// @file
/// @brief Ends a `RemoteServer` a fixture owns, before the fixture ends the server's worker pool.

namespace morph::ladder::testkit {

/// @brief Drops @p server and returns once nothing else holds it: from then on the server posts nothing to its pool.
///
/// Dropping the fixture's own reference is not enough. A task on the pool holds the server, and so does the server's
/// timer thread while one of its timers fires: a reported instant that is still ahead is checked again every
/// `ServerConfig::clockRecheck`, for as long as the server lives. Either may post one more task, and posting to a
/// destroyed pool writes to freed memory. Call this while the pool still runs.
///
/// It waits without a bound. A server that never goes is one a test still holds, and going on would free the pool
/// under it.
/// @param server The fixture's reference; empty afterwards. An empty one returns at once.
inline void releaseServer(std::shared_ptr<::morph::backend::RemoteServer>& server) {
    std::weak_ptr<::morph::backend::RemoteServer> const alive{server};
    server.reset();
    while (!alive.expired()) {
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
}

}  // namespace morph::ladder::testkit
