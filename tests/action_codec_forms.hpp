// SPDX-License-Identifier: Apache-2.0
//
// Two actions of one shape, one per codec form: CodecFormsDeclaredAction is declared here with BRIDGE_DECLARE_ACTION
// and registered by action_codec_forms_source.cpp, so its codecs are defined in that translation unit;
// CodecFormsInlineAction is registered with BRIDGE_REGISTER_ACTION in test_action_codec_forms.cpp, so its codecs are
// inline members of its trait specialisation. test_action_codec_forms.cpp feeds both the same values and bytes.
#pragma once

#include <cstdint>
#include <morph/core/bridge.hpp>
#include <morph/core/registry.hpp>
#include <morph/util/rational.hpp>
#include <string>
#include <vector>

struct CodecFormsDeclaredAction {
    std::string text;
    std::int32_t count = 0;
    std::vector<std::string> tags;
    morph::math::Rational amount;
};

struct CodecFormsDeclaredResult {
    std::string echoed;
    std::int64_t total = 0;
    std::vector<std::int32_t> parts;
};

struct CodecFormsInlineAction {
    std::string text;
    std::int32_t count = 0;
    std::vector<std::string> tags;
    morph::math::Rational amount;
};

struct CodecFormsInlineResult {
    std::string echoed;
    std::int64_t total = 0;
    std::vector<std::int32_t> parts;
};

struct CodecFormsModel {
    static CodecFormsDeclaredResult execute(const CodecFormsDeclaredAction& action) {
        return {.echoed = action.text, .total = action.count, .parts = {action.count}};
    }
    static CodecFormsInlineResult execute(const CodecFormsInlineAction& action) {
        return {.echoed = action.text, .total = action.count, .parts = {action.count}};
    }
};

BRIDGE_DECLARE_MODEL(CodecFormsModel, "CodecFormsModel")
BRIDGE_DECLARE_ACTION_4(CodecFormsModel, CodecFormsDeclaredAction, "CodecFormsDeclared", ::morph::model::Loggable::Yes)
