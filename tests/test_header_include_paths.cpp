// SPDX-License-Identifier: Apache-2.0

// A quoted include in a public header must name one file only, from every
// directory the library compiles in.
//
// MSVC, and clang when it targets Windows, look a quoted include up in the
// directory of every file on the include stack, not only the includer's. When
// a source file in src/tui includes a public header that says
// `#include "layout.hpp"`, both the header's sibling and src/tui/layout.hpp are
// candidates; clang reports that as -Wshadow-header,
// which the clang-cl build turns into an error. GCC and non-Windows clang
// search only the includer's directory, so no build there can show the
// collision. This case checks the rule statically instead, on every platform:
// for each quoted include in include/morph and each directory under src that
// holds a source file, the spelling resolved against that directory must not
// name an existing file other than the one the header means. A header that
// collides includes the sibling by `<morph/...>`, which only the include path
// resolves.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifndef MORPH_SOURCE_ROOT
#error "MORPH_SOURCE_ROOT is not defined - tests/CMakeLists.txt must forward the source tree's root"
#endif

namespace {

namespace fs = std::filesystem;

bool isHeader(const fs::path& path) {
    static const std::set<std::string> kExtensions{".hpp", ".h", ".ipp"};
    return kExtensions.contains(path.extension().string());
}

bool isSourceFile(const fs::path& path) {
    static const std::set<std::string> kExtensions{".cpp", ".cc", ".cxx"};
    return isHeader(path) || kExtensions.contains(path.extension().string());
}

// The same whitespace set as the C locale's isspace, so a CR left by a CRLF
// checkout is skipped like any other blank.
bool isBlank(char character) {
    return character == ' ' || character == '\t' || character == '\n' || character == '\r' || character == '\v' ||
           character == '\f';
}

std::string_view skipBlanks(std::string_view text) {
    while (!text.empty() && isBlank(text.front())) {
        text.remove_prefix(1);
    }
    return text;
}

// The spelling of `#include "spelling"` when the line is such a directive.
// Angle-bracket includes, other directives and an empty or unterminated
// quoted spelling yield nothing.
std::optional<std::string> quotedIncludeSpelling(std::string_view line) {
    line = skipBlanks(line);
    if (!line.starts_with('#')) {
        return std::nullopt;
    }
    line = skipBlanks(line.substr(1));
    constexpr std::string_view kDirective{"include"};
    if (!line.starts_with(kDirective)) {
        return std::nullopt;
    }
    line = skipBlanks(line.substr(kDirective.size()));
    if (!line.starts_with('"')) {
        return std::nullopt;
    }
    line.remove_prefix(1);
    const auto closing = line.find('"');
    if (closing == std::string_view::npos || closing == 0) {
        return std::nullopt;
    }
    return std::string{line.substr(0, closing)};
}

std::vector<std::string> quotedIncludes(const fs::path& header) {
    std::ifstream in{header};
    std::vector<std::string> spellings;
    std::string line;
    while (std::getline(in, line)) {
        if (auto spelling = quotedIncludeSpelling(line)) {
            spellings.push_back(std::move(*spelling));
        }
    }
    return spellings;
}

}  // namespace

TEST_CASE("A public header's quoted include names no other header from a directory under src", "[headers][platform]") {
    const fs::path root{MORPH_SOURCE_ROOT};
    const fs::path publicHeaders = root / "include" / "morph";
    const fs::path librarySources = root / "src";
    REQUIRE(fs::is_directory(publicHeaders));
    REQUIRE(fs::is_directory(librarySources));

    // Every directory a library translation unit or private header sits in can
    // be on the include stack when a public header is read.
    std::set<fs::path> includerDirectories;
    for (const auto& entry : fs::recursive_directory_iterator{librarySources}) {
        if (entry.is_regular_file() && isSourceFile(entry.path())) {
            includerDirectories.insert(entry.path().parent_path());
        }
    }
    REQUIRE_FALSE(includerDirectories.empty());

    std::size_t checkedIncludes = 0;
    std::vector<std::string> collisions;
    for (const auto& entry : fs::recursive_directory_iterator{publicHeaders}) {
        if (!entry.is_regular_file() || !isHeader(entry.path())) {
            continue;
        }
        for (const auto& spelling : quotedIncludes(entry.path())) {
            ++checkedIncludes;
            const fs::path meant = entry.path().parent_path() / spelling;
            for (const auto& directory : includerDirectories) {
                const fs::path candidate = directory / spelling;
                std::error_code error;
                if (fs::is_regular_file(candidate, error) && !fs::equivalent(candidate, meant, error)) {
                    collisions.push_back(fs::relative(entry.path(), root).generic_string() + ": \"" + spelling +
                                         "\" also names " + fs::relative(candidate, root).generic_string());
                }
            }
        }
    }

    // The walk must have seen the public headers' quoted includes, or an empty
    // collision list says nothing.
    REQUIRE(checkedIncludes > 0);
    std::ranges::sort(collisions);
    for (const auto& collision : collisions) {
        UNSCOPED_INFO(collision);
    }
    CHECK(collisions.empty());
}
