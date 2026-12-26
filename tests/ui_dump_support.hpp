// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace morph::ui::testing {

// `text`, a RecordingBackend's dump, without the widgets' numbers ("#12"): a part built again has new ones. A plain
// scan, not std::regex: libstdc++'s regex executor trips gcc's -Walloc-zero under -Werror.
inline std::string withoutNumbers(std::string_view text) {
    constexpr std::string_view kDigits = "0123456789";
    std::string out;
    while (!text.empty()) {
        std::size_t const mark = text.find('#');
        out += text.substr(0, mark);
        if (mark == std::string_view::npos) {
            break;
        }
        text.remove_prefix(mark + 1);
        std::size_t const digits = text.find_first_not_of(kDigits);
        if (digits == 0) {
            out += '#';
            continue;
        }
        text.remove_prefix(digits == std::string_view::npos ? text.size() : digits);
    }
    return out;
}

// `text` with every `word` in it replaced by `by`.
inline std::string replaced(std::string text, std::string_view word, std::string_view by) {
    for (std::size_t at = text.find(word); at != std::string::npos; at = text.find(word, at + by.size())) {
        text.replace(at, word.size(), by);
    }
    return text;
}

}  // namespace morph::ui::testing
