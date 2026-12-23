// SPDX-License-Identifier: Apache-2.0
//
// Compile-check fixture for DefinitionValues (see the try_compile() blocks after the action guard probes in
// tests/CMakeLists.txt). An action holds DefinitionValues inside an optional, where no check reaches it: must FAIL to
// compile, naming the nesting.

#include <morph/core/action_guard.hpp>
#include <morph/core/bridge.hpp>
#include <morph/forms/definition_check.hpp>
#include <optional>

namespace probe {

struct Save {
    using guard = morph::forms::DefinitionValuesGuard;
    std::optional<morph::forms::DefinitionValues> values;
};

struct Model {
    [[nodiscard]] morph::forms::IDefinitionSource const& definitions() const;
    [[nodiscard]] std::optional<morph::forms::DefinitionKey> expectedDefinition(Save const&) const;
    int execute(Save const&) { return 0; }
};

}  // namespace probe

BRIDGE_REGISTER_MODEL(probe::Model, "P_DefValNestedModel")
BRIDGE_REGISTER_ACTION(probe::Model, probe::Save, "P_DefValNestedSave")

int main() { return 0; }
