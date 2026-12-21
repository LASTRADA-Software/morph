// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <morph/core/action_refusal.hpp>
#include <string>
#include <utility>

/// @file
/// Domain exceptions. A model's `execute(...)` throws one of these; morph
/// captures it as a `std::exception_ptr` and delivers it to the caller's
/// `.onError(...)` callback. Each is an `ActionRefusal`, so over a socket its
/// code and `what()` string travel back in the error envelope. One base type,
/// so a caller can catch every bookmarks failure at once, and one subtype per
/// failure a caller treats differently.

namespace bookmarks {

/// @brief Base of every bookmarks-specific error a model throws.
struct BookmarksError : morph::model::ActionRefusal {
    /// @brief A refusal with the generic code `bookmarks.error`.
    /// @param message The text the caller reads.
    explicit BookmarksError(std::string message) : BookmarksError{"bookmarks.error", std::move(message)} {}

protected:
    /// @brief A refusal with a subtype's code.
    /// @param code    The refusal's code.
    /// @param message The text the caller reads.
    BookmarksError(std::string code, std::string message)
        : morph::model::ActionRefusal{std::move(code), {}, std::move(message)} {}
};

/// @brief No bookmark/tag exists at the given id — it never existed, or it
///        was deleted. Ownership does *not* come into it: a row that exists
///        but belongs to another principal is `Forbidden`, which is what
///        `BookmarkModel::loadOwned()` actually throws for that case.
struct NotFound : BookmarksError {
    /// @param message The text the caller reads.
    explicit NotFound(std::string message) : BookmarksError{"bookmarks.notFound", std::move(message)} {}
};

/// @brief An action's `validate()` rejected its input.
struct ValidationError : BookmarksError {
    /// @param message The text the caller reads.
    explicit ValidationError(std::string message) : BookmarksError{"bookmarks.validation", std::move(message)} {}
};

/// @brief A write lost a race: the target row changed between this
///        client's read and its write (a compare-and-swap conflict), or a `MergeTags`/rename would collide with an
///        existing tag name.
struct Conflict : BookmarksError {
    /// @param message The text the caller reads.
    explicit Conflict(std::string message) : BookmarksError{"bookmarks.conflict", std::move(message)} {}
};

/// @brief The caller is authenticated, but the target row exists and is
///        owned by a different principal. Distinguished from `NotFound`
///        deliberately: `docs/spec/security.md`'s registration/instance
///        hooks already keep a foreign id from being *reached* in most
///        cases (Task 14), but a model's own re-check (rule 1 — the local
///        backend enforces nothing) needs its own typed signal, and the
///        expected-strain-points test for "local mode has no authorization
///        at all" (Task 15) specifically wants to see this thrown, not a
///        NotFound that would quietly look like the row never existed.
struct Forbidden : BookmarksError {
    /// @param message The text the caller reads.
    explicit Forbidden(std::string message) : BookmarksError{"bookmarks.forbidden", std::move(message)} {}
};

/// @brief An import chunk (or other bounded payload) exceeded this rung's
///        own size bound, distinct from the transport's own message-size
///        limit (`docs/spec/security.md`) which rejects the call before a
///        model ever sees it.
struct TooLarge : BookmarksError {
    /// @param message The text the caller reads.
    explicit TooLarge(std::string message) : BookmarksError{"bookmarks.tooLarge", std::move(message)} {}
};

}  // namespace bookmarks
