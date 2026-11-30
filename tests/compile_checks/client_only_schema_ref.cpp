// SPDX-License-Identifier: Apache-2.0
//
// Runtime check for `x-key` and `x-ref` under MORPH_CLIENT_ONLY. BRIDGE_REGISTER_RECORD expands to nothing there, so
// the record registry is empty: nothing is inferred, no type gets `x-key`, and a `FieldMeta::ref` is emitted without
// being checked against a registry (a check would refuse every declared ref). Exits 0 when all of that holds.

#include <array>
#include <cstdint>
#include <exception>
#include <morph/core/records.hpp>
#include <morph/forms/forms.hpp>
#include <print>
#include <string>

struct CoSchemaId {
    std::int64_t value{0};
    [[nodiscard]] bool hasValue() const { return value != 0; }
    [[nodiscard]] std::int64_t operator*() const { return value; }
};

template <>
struct glz::meta<CoSchemaId> {
    static constexpr auto value = &CoSchemaId::value;
};

struct CoSchemaRow {
    CoSchemaId id;
};

BRIDGE_REGISTER_RECORD(CoSchemaRow, "CoSchemaRow")

struct CoSchemaAction {
    CoSchemaId inferred;
    std::int64_t declared{};
    std::int64_t suppressed{};

    static constexpr std::array<morph::forms::FieldMeta, 2> fieldMetadata{
        morph::forms::FieldMeta{.field = "declared"}.withRef("CoSchemaRow"),
        morph::forms::FieldMeta{.field = "suppressed"}.withRef("-"),
    };
};

int main() {
    try {
        std::string const& action = morph::forms::schemaJson<CoSchemaAction>();
        std::string const& row = morph::forms::schemaJson<CoSchemaRow>();
        bool const declaredEmitted = action.contains(R"("x-ref":"CoSchemaRow")");
        // One `x-ref`, the declared one: the strong-id member is not inferred, `"-"` writes nothing.
        bool const nothingInferred = action.find("x-ref") == action.rfind("x-ref");
        bool const noKey = !row.contains("x-key");
        if (declaredEmitted && nothingInferred && noKey) {
            return 0;
        }
        std::println(stderr, "declaredEmitted={} nothingInferred={} noKey={}\n{}\n{}", declaredEmitted,
                     nothingInferred, noKey, action, row);
        return 1;
    } catch (std::exception const&) {
        // A declared ref was refused: exit 2.
        return 2;
    }
}
