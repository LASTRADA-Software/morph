// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <morph/export.hpp>
#include <string>
#include <string_view>
#include <vector>

/// @file
/// @brief How large a document is, measured against the bounds of the loader.
///
/// Specified in `docs/spec/ui/document.md`, "Refusals".

namespace morph::ui {

/// @brief A place in a document and how much is there.
struct DocumentPlace {
    /// @brief Its JSON Pointer.
    std::string path;
    /// @brief The levels it is deep, or the nodes it has.
    std::size_t size = 0;
};

/// @brief What `documentSize` measures.
struct DocumentSize {
    /// @brief The bytes of the text.
    std::size_t bytes = 0;
    /// @brief The most objects and arrays any point of the text is inside, which `kMaxJsonDepth` bounds.
    std::size_t nesting = 0;
    /// @brief The deepest objects or arrays that hold no other, at most two, the deepest first and in document order
    ///        where two are as deep.
    std::vector<DocumentPlace> deepest;
    /// @brief The expression with the most nodes, which `kMaxExpressionNodes` bounds, the first of several; its size
    /// is
    ///        0 when the document has none. A constant written plainly (`"text": "x"`) is not listed.
    DocumentPlace largestExpression;
};

/// @brief Measures a document without loading it, so also one that the loader refuses for its size, however deep.
///
/// The nodes of an expression are counted as the loader counts them. The text with its parts put in at their places is
/// not measured here: `loadDocumentText` computes that, and names it when it is over the bound.
/// @param text The document's JSON. Text that is not JSON is measured as far as it can be read.
/// @return The size.
[[nodiscard]] MORPH_API DocumentSize documentSize(std::string_view text);

}  // namespace morph::ui
