// SPDX-License-Identifier: Apache-2.0
//
// ladder_lims_server: serves lims' screens and models over a Qt WebSocket, behind `LimsAuthorizer`. A client signs in
// on the public login screen; the token it gets is what every later call carries, and the role-gated actions check
// the roles `AssignRole` gave its principal.
//
// Environment: LIMS_TOKEN_SECRET (required, non-empty), LIMS_PORT (default 8771), LIMS_DB (default lims.db).
// LIMS_CHAT_CONFIG names a chat configuration file (docs/spec/ui/chat.md), which turns the screens' chat on; one that
// does not work stops the server, rather than leave it running with no chat and no word why.
// The server's own clients act as `system:events` (and, from the billing schedule and the posting wiring,
// `system:billing-schedule` and `system:posting`); each needs `LimsRole::Service` at every company it serves,
// assigned by a supervisor like any role.

#include <QCoreApplication>
#include <QObject>
#include <QTimer>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <lims_screens.hpp>
#include <memory>
#include <morph/core/executor.hpp>
#include <morph/core/remote.hpp>
#include <morph/journal/file_action_log.hpp>
#include <morph/qt/qt_chat_provider.hpp>
#include <morph/qt/qt_executor.hpp>
#include <morph/qt/qt_transcriber.hpp>
#include <morph/qt/qt_websocket_server.hpp>
#include <morph/session/session_auth.hpp>
#include <morph/ui/chat/config.hpp>
#include <morph/ui/chat/service.hpp>
#include <morph/ui/service.hpp>
#include <string>
#include <string_view>

#include "lims/app/billing_scheduler.hpp"
#include "lims/app/event_wiring.hpp"
#include "lims/app/internal_client.hpp"
#include "lims/app/ledger_wiring.hpp"
#include "lims/app/lims_authorizer.hpp"
#include "lims/app/service_principals.hpp"
#include "lims/lab/db/database.hpp"
#include "lims/lab/models/ignition_model.hpp"
#include "lims/lab/models/sample_model.hpp"
#include "lims/org/models/auth_model.hpp"
#include "lims/org/models/org_model.hpp"
#include "lims/posting/ledger_port.hpp"

namespace {

/// @brief The value of environment variable @p name, or @p fallback when it is unset.
/// @param name     The variable.
/// @param fallback What an unset one reads as.
/// @return The value.
std::string environment(char const* name, std::string_view fallback) {
    char const* const value =
        std::getenv(name);  // NOLINT(concurrency-mt-unsafe): read once, before any thread starts.
    return value == nullptr ? std::string{fallback} : std::string{value};
}

}  // namespace

int main(int argc, char** argv) {
    try {
        QCoreApplication const app{argc, argv};
        std::string const secret = environment("LIMS_TOKEN_SECRET", "");
        if (secret.empty()) {
            std::cerr << "lims-server: LIMS_TOKEN_SECRET must be set to a non-empty value\n";
            return 1;
        }
        auto const port = static_cast<std::uint16_t>(std::stoul(environment("LIMS_PORT", "8771")));
        lims::db::setup("DRIVER=SQLite3;Database=" + environment("LIMS_DB", "lims.db"));
        // The issuer LimsLogin mints with and the authoriser's verifier share one secret, so a token minted here
        // verifies here.
        lims::auth::setTokenIssuer(std::make_shared<morph::session::TokenIssuer>(secret, morph::session::hmacSha256));
        auto bundle = lims::screens::bundle();
        if (!bundle) {
            std::cerr << "lims-server: the screens do not build: " << bundle.error().message() << '\n';
            return 1;
        }
        // Ignition tests journal through their registration. A sample journals for itself, refusals included, so its
        // log is attached to each model instance and not to its holder, which would write every action twice; its
        // audit trail is read back from that log.
        morph::qt::QtExecutor journalOwner;
        lims::attachIgnitionLog(std::make_shared<morph::journal::FileActionLog>(
            journalOwner, std::filesystem::current_path() / "lims_ignition_actions.jsonl"));
        lims::attachSampleLog(std::make_shared<morph::journal::FileActionLog>(
            journalOwner, std::filesystem::current_path() / "lims_sample_actions.jsonl"));
        morph::exec::ThreadPoolExecutor chatWorkers{2};
        morph::exec::ThreadPoolExecutor workers{4};
        morph::backend::ServerConfig config;
        config.services.push_back(std::make_shared<morph::ui::UiService>(*bundle));
        QObject providerOwner;
        if (std::string const path = environment("LIMS_CHAT_CONFIG", ""); !path.empty()) {
            auto const chatConfig = morph::ui::chat::loadChatConfig(path);
            if (!chatConfig) {
                std::cerr << "lims-server: " << chatConfig.error() << '\n';
                return 1;
            }
            auto provider = morph::qt::makeQtChatProvider(chatConfig->provider, &providerOwner);
            if (!provider) {
                std::cerr << "lims-server: " << provider.error() << '\n';
                return 1;
            }
            morph::ui::chat::ChatOptions chat;
            chat.configure(*chatConfig);
            chat.provider = *provider;
            chat.worker = &chatWorkers;
            chat.bundle = *bundle;
            if (chatConfig->transcription) {
                auto transcriber = morph::qt::makeQtTranscriber(*chatConfig->transcription, &providerOwner);
                if (!transcriber) {
                    std::cerr << "lims-server: " << transcriber.error() << '\n';
                    return 1;
                }
                chat.transcriber = *transcriber;
            }
            config.services.push_back(std::make_shared<morph::ui::chat::ChatService>(std::move(chat)));
        }
        auto const server = std::make_shared<morph::backend::RemoteServer>(
            workers,
            std::make_shared<lims::auth::LimsAuthorizer>(
                secret, morph::session::hmacSha256,
                [](std::string_view principal) { return lims::OrgModel::rolesAnywhere(principal); }),
            config);
        morph::qt::QtWebSocketServer socket{*server, port};
        if (!socket.listen()) {
            std::cerr << "lims-server: cannot listen on port " << port << '\n';
            return 1;
        }
        std::cout << "lims-server: listening on ws://127.0.0.1:" << socket.port() << '\n' << std::flush;
        // The server's own clients, and one thread their blocking passes run on: a relay pass waits for billing's
        // answers, and waiting on the Qt thread would stall every socket this server serves. Declared in the order
        // that tears down safely: the timer stops first, `background` joins its thread, then the client releases its
        // bridge before `server` goes.
        lims::app::InternalClient events{*server, secret, std::string{lims::app::kEventsPrincipal}};
        lims::app::InternalClient schedule{*server, secret, std::string{lims::app::kSchedulePrincipal}};
        lims::app::BillingScheduler scheduler{schedule};
        lims::app::InternalClient posting{*server, secret, std::string{lims::app::kPostingPrincipal}};
        // The posting mode decision 38 names.
        lims::app::installLedgerPort(posting, lims::PostingMode::Dispatched);
        morph::exec::ThreadPoolExecutor background{1};
        // Lab's events reach billing through this relay; a pass that fails is logged and retried on the next tick,
        // since the batch stays unmarked.
        QTimer relayTimer;
        QObject::connect(&relayTimer, &QTimer::timeout, [&background, &events] {
            background.post([&events] {
                try {
                    static_cast<void>(lims::app::relayLabEvents(events));
                } catch (std::exception const& error) {
                    std::cerr << "lims-server: event relay: " << error.what() << '\n';
                }
            });
        });
        relayTimer.start(1000);
        // The billing schedule: once now, which resumes a run a restart interrupted, then every ten seconds, one batch
        // per run per tick.
        auto const tickSchedule = [&background, &scheduler] {
            background.post([&scheduler] {
                try {
                    static_cast<void>(scheduler.tick());
                } catch (std::exception const& error) {
                    std::cerr << "lims-server: billing schedule: " << error.what() << '\n';
                }
            });
        };
        tickSchedule();
        QTimer scheduleTimer;
        QObject::connect(&scheduleTimer, &QTimer::timeout, tickSchedule);
        scheduleTimer.start(10'000);
        int const code = QCoreApplication::exec();
        lims::setLedgerPort({});
        lims::auth::setTokenIssuer(nullptr);
        return code;
    } catch (std::exception const& error) {
        std::cerr << "lims-server: " << error.what() << '\n';
        return 1;
    }
}
