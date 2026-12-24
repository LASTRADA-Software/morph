// SPDX-License-Identifier: Apache-2.0
//
// Link check for the client's forms of a procedure registration, built with MORPH_CLIENT_ONLY: the procedure
// function is declared and never defined, as in a client that only calls it. Both forms must compile, link, and
// register the action's id; a registration that reached for the function would fail the link.

#include <core/async/Task.hpp>
#include <morph/core/bridge.hpp>
#include <morph/core/procedure.hpp>
#include <morph/core/registry.hpp>
#include <string_view>

struct ClientProcedureAction {
    int amount = 0;
};

struct ClientOnlyFormAction {
    int amount = 0;
};

// Declared, deliberately never defined.
core::async::Task<int> clientProcedure(const ClientProcedureAction& action,
                                       morph::procedure::ProcedureContext& context);

BRIDGE_REGISTER_PROCEDURE(ClientProcedureAction, clientProcedure, "ClientProcedure")
BRIDGE_REGISTER_PROCEDURE_FOR_CLIENT(ClientOnlyFormAction, int, "ClientOnlyForm")

int main() {
    bool const named =
        morph::model::ActionTraits<ClientProcedureAction>::typeId() == std::string_view{"ClientProcedure"} &&
        morph::model::ActionTraits<ClientOnlyFormAction>::typeId() == std::string_view{"ClientOnlyForm"};
    return named ? 0 : 1;
}
