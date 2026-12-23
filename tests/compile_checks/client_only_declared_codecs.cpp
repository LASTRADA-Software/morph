// SPDX-License-Identifier: Apache-2.0
//
// Under MORPH_CLIENT_ONLY a BRIDGE_DECLARE_ACTION header defines the action's codecs inline, because a pure client has
// no .cpp that calls BRIDGE_REGISTER_ACTION_SOURCE. This program declares an action, never registers it, and calls its
// codecs: it links only while the header holds their definitions, and exits 0 when they round-trip.

#include <cstdint>
#include <morph/core/registry.hpp>
#include <print>
#include <string>

struct CoDeclaredAction {
    std::string name;
    std::int32_t count = 0;
};

struct CoDeclaredResult {
    std::int32_t doubled = 0;
};

struct CoDeclaredModel {
    CoDeclaredResult execute(const CoDeclaredAction& action);
};

BRIDGE_DECLARE_MODEL(CoDeclaredModel, "CoDeclaredModel")
BRIDGE_DECLARE_ACTION_4(CoDeclaredModel, CoDeclaredAction, "CoDeclaredAction", ::morph::model::Loggable::Yes)

// NOLINTNEXTLINE(bugprone-exception-escape): a probe; an uncaught failure ends the process, which the harness reads as a failure.
int main() {
    using Traits = morph::model::ActionTraits<CoDeclaredAction>;
    std::string const action = Traits::toJson(CoDeclaredAction{.name = "n", .count = 3});
    std::string const result = Traits::resultToJson(CoDeclaredResult{.doubled = 6});
    if (Traits::fromJson(action).count != 3 || Traits::resultFromJson(result).doubled != 6) {
        std::println(stderr, "declared codecs did not round-trip: {} {}", action, result);
        return 1;
    }
    return 0;
}
