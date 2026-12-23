// SPDX-License-Identifier: Apache-2.0
//
// Compile-only probe: a translation unit that includes a header written with BRIDGE_DECLARE_ACTION, and does nothing
// else, must not instantiate the action's JSON codecs. Those belong to the one translation unit that calls
// BRIDGE_REGISTER_ACTION_SOURCE.
//
// The action holds a member whose glaze writer and reader fail a static_assert when instantiated, so the probe
// compiles only while nothing in it instantiates a codec over the action. The fingerprint stays compilable: the
// member declares a shape tag, so payloadFingerprint never asks glaze for its codec.
//
// Built by tests/CMakeLists.txt twice, as a static library (a declared action has no registering .cpp here, so the
// link canary would refuse an executable):
//   - as is: must compile;
//   - with MORPH_PROBE_INSTANTIATE_CODEC: writes the action through glaze directly and must fail, which proves the
//     poisoned member fires when a codec is instantiated.
#include <glaze/glaze.hpp>
#include <morph/core/registry.hpp>
#include <string>
#include <string_view>

struct CodecProbePoison {
    int value = 0;
};

template <>
struct morph::model::PayloadShapeTag<CodecProbePoison> {
    static std::string_view name() { return "CodecProbePoison"; }
};

template <typename T>
inline constexpr bool kCodecProbeNever = false;

namespace glz {
template <>
struct to<JSON, CodecProbePoison> {
    template <auto Opts>
    static void op(auto&& value, auto&&... /*rest*/) {
        static_assert(kCodecProbeNever<decltype(value)>, "a codec over CodecProbeAction was instantiated");
    }
};
template <>
struct from<JSON, CodecProbePoison> {
    template <auto Opts>
    static void op(auto&& value, auto&&... /*rest*/) {
        static_assert(kCodecProbeNever<decltype(value)>, "a codec over CodecProbeAction was instantiated");
    }
};
}  // namespace glz

struct CodecProbeAction {
    CodecProbePoison poison;
};

struct CodecProbeResult {
    CodecProbePoison poison;
};

struct CodecProbeModel {
    CodecProbeResult execute(const CodecProbeAction& action);
};

BRIDGE_DECLARE_MODEL(CodecProbeModel, "CodecProbeModel")
BRIDGE_DECLARE_ACTION_4(CodecProbeModel, CodecProbeAction, "CodecProbeAction", ::morph::model::Loggable::Yes)

std::string_view codecProbeTypeId() { return morph::model::ActionTraits<CodecProbeAction>::typeId(); }

#ifdef MORPH_PROBE_INSTANTIATE_CODEC
std::string codecProbeWrite() {
    std::string out;
    static_cast<void>(glz::write<glz::opts{}>(CodecProbeAction{}, out));
    return out;
}
#endif
