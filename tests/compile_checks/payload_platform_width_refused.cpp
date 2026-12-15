// SPDX-License-Identifier: Apache-2.0
//
// Compile-check fixture for the payload shape (see the try_compile() block after the action guard checks in
// tests/CMakeLists.txt). MORPH_PROBE picks one payload, each nesting one platform-width scalar a different way; the
// unit must FAIL to compile with the diagnostic naming that type, which test_journal_payload_evolution.cpp checks from
// the recorded outcome. One payload per compile, because MSVC reports only the first failed assertion of a unit.

#include <cstddef>
#include <map>
#include <morph/core/payload_schema.hpp>
#include <optional>
#include <string>
#include <vector>

namespace probe {

#if MORPH_PROBE == 1
// Where `long` is 64 bits wide it is accepted and renders as `std::int64_t` does; the probe says so, so the configure
// check can tell that from a missing refusal.
static_assert(sizeof(long) != 8, "probe: long is 64 bits here");
struct Inner {
    std::optional<std::vector<long>> values;
};
struct Payload {
    Inner inner;
};
#elif MORPH_PROBE == 2
static_assert(sizeof(unsigned long) != 8, "probe: unsigned long is 64 bits here");
struct Payload {
    std::map<std::string, unsigned long> counts;
};
#elif MORPH_PROBE == 3
enum class WideKind : wchar_t { first };
struct Payload {
    WideKind kind = WideKind::first;
};
#else
struct Row {
    long double amount = 0;
};
struct Payload {
    std::vector<Row> rows;
};
#endif

std::size_t probeShape() { return morph::model::payloadShapeString<Payload>().size(); }

}  // namespace probe
