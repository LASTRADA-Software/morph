// SPDX-License-Identifier: Apache-2.0

#include <morph/client/browser_files.hpp>
#include <utility>

namespace morph::client {

std::string BrowserFileTable::add(BrowserFile file) {
    std::string token = std::string{kBrowserFileScheme} + std::to_string(_next++);
    _files.emplace(token, std::move(file));
    return token;
}

BrowserFile const* BrowserFileTable::find(std::string_view token) const {
    auto const found = _files.find(token);
    return found == _files.end() ? nullptr : &found->second;
}

void BrowserFileTable::release(std::string_view token) {
    auto const found = _files.find(token);
    if (found != _files.end()) {
        _files.erase(found);
    }
}

void BrowserFileTable::releaseAll() { _files.clear(); }

}  // namespace morph::client
