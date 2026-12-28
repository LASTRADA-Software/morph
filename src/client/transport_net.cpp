// SPDX-License-Identifier: Apache-2.0

#include <exception>
#include <expected>
#include <memory>
#include <morph/client/transport.hpp>
#include <morph/net/socket_backend.hpp>
#include <optional>
#include <string>
#include <utility>

namespace morph::client::detail {

std::expected<RemoteTransport, std::string> socketTransport(ui::AppContext& context, std::string const& url,
                                                            std::optional<release::Agreement> release) {
    try {
        net::SocketBackend::Config config;
        config.release = std::move(release);
        auto made = std::make_unique<net::SocketBackend>(*context.ioLoop(), url, config);
        backend::IEnvelopeTransport* const requests = made.get();
        return RemoteTransport{.backend = std::move(made), .requests = requests};
    } catch (std::exception const& error) {
        return std::unexpected(std::string{error.what()});
    }
}

std::expected<RemoteTransport, std::string> socketTransport(std::string const& url, bool retryFirstConnect) {
    try {
        net::SocketBackend::Config config;
        config.retryFirstConnect = retryFirstConnect;
        auto made = std::make_unique<net::SocketBackend>(url, config);
        backend::IEnvelopeTransport* const requests = made.get();
        return RemoteTransport{.backend = std::move(made), .requests = requests};
    } catch (std::exception const& error) {
        return std::unexpected(std::string{error.what()});
    }
}

}  // namespace morph::client::detail
