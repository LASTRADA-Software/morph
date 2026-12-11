// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>
#include <string_view>

namespace morph::qt::detail {

/// What a secret is replaced with in text relayed to a person.
inline constexpr std::string_view kRedacted = "[redacted]";

// @p text with every occurrence of @p secret replaced by `kRedacted`. A provider's error text is relayed to the
// person, and a misbehaving provider or proxy may echo the credential it was sent.
[[nodiscard]] inline std::string redacted(std::string text, std::string_view secret) {
    if (secret.empty()) {
        return text;
    }
    for (auto at = text.find(secret); at != std::string::npos; at = text.find(secret, at)) {
        text.replace(at, secret.size(), kRedacted);
        at += kRedacted.size();
    }
    return text;
}

}  // namespace morph::qt::detail
