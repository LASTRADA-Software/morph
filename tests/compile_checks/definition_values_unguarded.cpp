// SPDX-License-Identifier: Apache-2.0
//
// Compile-check fixture for DefinitionValues (see the try_compile() blocks after the action guard probes in
// tests/CMakeLists.txt). An action carries DefinitionValues and declares no guard, so its values would reach the
// handler unchecked: must FAIL to compile, naming the missing guard.

#include <morph/core/bridge.hpp>
#include <morph/forms/definition_values.hpp>

namespace probe {

struct Save {
    morph::forms::DefinitionValues values;
};

struct Model {
    int execute(Save const&) { return 0; }
};

}  // namespace probe

BRIDGE_REGISTER_MODEL(probe::Model, "P_DefValUnguardedModel")
BRIDGE_REGISTER_ACTION(probe::Model, probe::Save, "P_DefValUnguardedSave")

int main() { return 0; }
