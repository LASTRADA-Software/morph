// SPDX-License-Identifier: Apache-2.0
//
// A `RemoteServer` on a two-thread pool and one connection, driven from the calling thread one call at a time: what
// the benchmarks that measure a remote execute share. The server is reached through `handle` with an encoded envelope,
// as a transport reaches it, so no socket and no client are involved.

#pragma once

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <latch>
#include <memory>
#include <morph/core/backend.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/remote.hpp>
#include <morph/core/wire.hpp>
#include <morph/session/session.hpp>
#include <semaphore>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace morph::bench {

class RemoteRig {
public:
    /// Starts the server and registers one instance of @p modelType on a connection of its own.
    /// @param modelType A registered model type id.
    /// @param authorizer Consulted for every call; null for allow-all.
    explicit RemoteRig(std::string_view modelType, std::shared_ptr<::morph::session::IAuthorizer> authorizer = nullptr)
        : _server{std::make_shared<::morph::backend::RemoteServer>(_pool, std::move(authorizer))},
          _cid{_server->openConnection()} {
        auto const reply = ::morph::wire::decode(
            _server->handleInline(::morph::wire::encode(::morph::wire::makeRegister(std::string{modelType})), _cid));
        REQUIRE(reply.kind == "ok");
        _instance = reply.modelId;
    }

    /// @return The registered instance's id.
    [[nodiscard]] std::uint64_t instance() const { return _instance; }

    // One call, waited out. The message is copied here, as a transport copies its frame's payload to hand it over.
    // Returns whether it was answered `ok`; a failed call aborts the run rather than count a refusal as a call.
    void call(std::string const& message) {
        std::binary_semaphore answered{0};
        bool ok = false;
        _server->handle(
            std::string{message},
            [&answered, &ok](std::string const& reply) {
                ok = reply.find("\"kind\":\"ok\"") != std::string::npos;
                answered.release();
            },
            _cid);
        answered.acquire();
        if (!ok) {
            static_cast<void>(std::fputs("execute was refused\n", stderr));
            std::abort();
        }
    }

    // Waits until the server has finished what a reply leaves behind on its strands.
    void quiesce() {
        std::this_thread::sleep_for(std::chrono::milliseconds{20});
        std::latch done{1};
        _server->strand().post([&done] { done.count_down(); });
        done.wait();
    }

private:
    ::morph::exec::ThreadPoolExecutor _pool{2};
    std::shared_ptr<::morph::backend::RemoteServer> _server;
    ::morph::backend::ConnectionId _cid;
    std::uint64_t _instance = 0;
};

}  // namespace morph::bench
