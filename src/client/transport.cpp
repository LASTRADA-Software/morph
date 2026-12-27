// SPDX-License-Identifier: Apache-2.0

#include <expected>
#include <morph/client/transport.hpp>
#include <morph/ui/frontend.hpp>
#include <optional>
#include <string>
#include <utility>

namespace morph::client {

std::expected<RemoteTransport, std::string> makeTransport(ui::AppContext& context,
                                                          [[maybe_unused]] std::string const& url,
                                                          [[maybe_unused]] std::optional<release::Agreement> release) {
    if (context.ioLoop() != nullptr) {
#if MORPH_CLIENT_TRANSPORT_NET
        return detail::socketTransport(context, url, std::move(release));
#else
        return std::unexpected(std::string{"this frontend connects with morph::net, which is not built here"});
#endif
    }
#if MORPH_CLIENT_TRANSPORT_QT
    return detail::qtTransport(url, std::move(release));
#else
    return std::unexpected(std::string{"this frontend connects with Qt WebSockets, which are not built here"});
#endif
}

}  // namespace morph::client
