// SPDX-License-Identifier: Apache-2.0

// The file side channel's store (spec 6 §18): chunked uploads, capability references bound to a principal, and
// the bounds of MemoryFileStore.

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <expected>
#include <memory>
#include <morph/core/remote.hpp>
#include <morph/core/wire.hpp>
#include <morph/ui/file_store.hpp>
#include <morph/ui/service.hpp>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui_service_support.hpp"

using morph::ui::FileError;
using morph::ui::FileInfo;
using morph::ui::MemoryFileStore;
using morph::ui::MemoryFileStoreOptions;

namespace {

FileInfo info(std::size_t size) { return FileInfo{.name = "report.pdf", .type = "application/pdf", .size = size}; }

}  // namespace

// Mutation: accept a chunk at any offset (the repeated chunk is appended twice).
TEST_CASE("MemoryFileStore takes an upload in order, and files it only when complete", "[ui][files]") {
    MemoryFileStore store;
    auto const upload = store.begin("ann", info(6));
    REQUIRE(upload.has_value());
    CHECK(store.append("ann", *upload, 0, "abc") == std::size_t{3});
    CHECK(store.append("ann", *upload, 0, "abc").error() == FileError::BadOffset);  // a repeat is refused
    CHECK(store.finish("ann", *upload).error() == FileError::Incomplete);
    CHECK(store.append("ann", *upload, 3, "defg").error() == FileError::TooLarge);  // past the announced size
    CHECK(store.append("ann", *upload, 3, "def") == std::size_t{6});
    auto const ref = store.finish("ann", *upload);
    REQUIRE(ref.has_value());
    CHECK(ref->starts_with("file:"));
    CHECK(ref->size() == 5 + 32);

    auto const whole = store.read("ann", *ref, 0, 100);
    REQUIRE(whole.has_value());
    CHECK(whole->bytes == "abcdef");
    CHECK(whole->info.size == 6);
    CHECK(whole->info.name == "report.pdf");
    CHECK(store.read("ann", *ref, 2, 3)->bytes == "cde");
    CHECK(store.read("ann", *ref, 9, 3)->bytes.empty());
    CHECK(store.finish("ann", *upload).error() == FileError::NotFound);  // an upload files once
}

// Mutation: skip the principal check in read (bob reads ann's file).
TEST_CASE("An upload id and a reference work only for the principal they were made for", "[ui][files]") {
    MemoryFileStore store;
    auto const upload = store.begin("ann", info(1));
    REQUIRE(upload.has_value());
    CHECK(store.append("bob", *upload, 0, "x").error() == FileError::NotFound);
    CHECK(store.finish("bob", *upload).error() == FileError::NotFound);
    REQUIRE(store.append("ann", *upload, 0, "x").has_value());
    auto const ref = store.finish("ann", *upload);
    REQUIRE(ref.has_value());
    CHECK(store.read("bob", *ref, 0, 1).error() == FileError::NotFound);  // the same answer as a missing file
    CHECK(store.read("ann", "file:00000000000000000000000000000000", 0, 1).error() == FileError::NotFound);

    auto const issued = store.issue("bob", FileInfo{.name = "out.csv", .type = "text/csv", .size = 0}, "a,b\n");
    REQUIRE(issued.has_value());
    CHECK(store.read("bob", *issued, 0, 100)->bytes == "a,b\n");
    CHECK(store.read("bob", *issued, 0, 100)->info.size == 4);
    CHECK(store.read("ann", *issued, 0, 100).error() == FileError::NotFound);
}

TEST_CASE("References are distinct and unguessable in form", "[ui][files]") {
    std::set<std::string> seen;
    for (int i = 0; i < 1000; ++i) {
        std::string const ref = morph::ui::newFileRef();
        CHECK(ref.find_first_not_of("0123456789abcdef", 5) == std::string::npos);
        seen.insert(ref);
    }
    CHECK(seen.size() == 1000);
}

// Mutation: leave in-progress uploads out of the quota (the second begin is accepted).
TEST_CASE("MemoryFileStore bounds a file and a principal, and an upload that stalls expires", "[ui][files]") {
    auto now = std::chrono::steady_clock::time_point{};
    MemoryFileStore store{MemoryFileStoreOptions{
        .maxFileBytes = 10, .maxBytesPerPrincipal = 15, .uploadTtl = std::chrono::seconds{60}, .clock = [&] {
            return now;
        }}};
    CHECK(store.begin("ann", info(11)).error() == FileError::TooLarge);
    auto const first = store.begin("ann", info(10));
    REQUIRE(first.has_value());
    CHECK(store.begin("ann", info(6)).error() == FileError::OverQuota);  // 10 announced + 6 > 15
    CHECK(store.begin("bob", info(10)).has_value());                     // another principal's quota
    CHECK(store.issue("ann", info(0), std::string(6, 'x')).error() == FileError::OverQuota);

    now += std::chrono::seconds{61};  // the first upload stalls past the TTL and frees its share
    CHECK(store.append("ann", *first, 0, "x").error() == FileError::NotFound);
    CHECK(store.begin("ann", info(10)).has_value());
}

// Mutation: issue a file larger than the per-file cap (the reference comes back), or misname an error.
TEST_CASE("file store: issuing a file over the per-file cap is too large, and every error has its text",
          "[ui][file-store]") {
    using morph::ui::FileError;
    using morph::ui::fileErrorText;
    MemoryFileStore store{
        MemoryFileStoreOptions{.maxFileBytes = 4, .maxBytesPerPrincipal = 100, .uploadTtl = {}, .clock = {}}};
    CHECK(store.issue("ann", FileInfo{.name = "big", .type = "text/plain", .size = 0}, std::string(5, 'x')).error() ==
          FileError::TooLarge);
    CHECK(store.issue("ann", FileInfo{.name = "ok", .type = "text/plain", .size = 0}, "1234").has_value());
    CHECK(fileErrorText(FileError::NotFound) == "not found");
    CHECK(fileErrorText(FileError::TooLarge) == "too large");
    CHECK(fileErrorText(FileError::OverQuota) == "over quota");
    CHECK(fileErrorText(FileError::BadOffset) == "bad offset");
    CHECK(fileErrorText(FileError::Incomplete) == "incomplete");
    CHECK(fileErrorText(static_cast<FileError>(200)) == "incomplete");
}

// Mutation: leave a file's name and type out of the bounds, or count only its bytes (zero-byte files with long names
// are kept without limit).
TEST_CASE("MemoryFileStore bounds a file's name and type, and how many files and uploads a principal holds",
          "[ui][files]") {
    // The defaults: a name and type of at most 1024 bytes together, and at most 4096 files and uploads a principal.
    MemoryFileStore store;
    auto const described = [](std::size_t nameBytes, std::size_t typeBytes) {
        return FileInfo{.name = std::string(nameBytes, 'n'), .type = std::string(typeBytes, 't'), .size = 0};
    };
    CHECK(store.begin("ann", described(1000, 25)) == std::unexpected(FileError::TooLarge));
    CHECK(store.issue("ann", described(1025, 0), {}) == std::unexpected(FileError::TooLarge));
    auto const upload = store.begin("ann", described(1000, 24));
    REQUIRE(upload.has_value());
    CHECK(store.finish("ann", *upload).has_value());
    CHECK(store.issue("ann", described(0, 1024), {}).has_value());

    // Zero-byte files count: with one upload in progress, the principal's files fill its 4096.
    auto const open = store.begin("ann", described(1, 1));
    REQUIRE(open.has_value());
    for (std::size_t filed = 2; filed < 4095; ++filed) {
        REQUIRE(store.issue("ann", described(1, 1), {}).has_value());
    }
    CHECK(store.begin("ann", described(1, 1)) == std::unexpected(FileError::OverQuota));
    CHECK(store.issue("ann", described(1, 1), {}) == std::unexpected(FileError::OverQuota));
    CHECK(store.begin("bob", described(1, 1)).has_value());  // another principal's count

    // A refused call keeps nothing: the upload in progress still files, and the count stays full.
    CHECK(store.finish("ann", *open).has_value());
    CHECK(store.issue("ann", described(1, 1), {}) == std::unexpected(FileError::OverQuota));
}

// Mutation: free only the principal's files (its upload in progress still takes chunks), or every principal's (bob's
// file is gone).
TEST_CASE("MemoryFileStore frees a principal's files and uploads when told its last session closed, and no one else's",
          "[ui][files]") {
    MemoryFileStore store{MemoryFileStoreOptions{.maxFileBytes = 10,
                                                 .maxBytesPerPrincipal = 10,
                                                 .maxDescriptionBytes = 1024,
                                                 .maxFilesPerPrincipal = 4096,
                                                 .uploadTtl = std::chrono::seconds{3600},
                                                 .clock = {}}};
    auto const annFile = store.issue("ann", info(0), "0123456789");
    auto const bobFile = store.issue("bob", info(0), "b");
    auto const bobUpload = store.begin("bob", info(1));
    auto const pending = store.begin("ann", info(0));
    REQUIRE((annFile && bobFile && bobUpload && pending));
    CHECK(store.issue("ann", info(0), "x").error() == FileError::OverQuota);

    store.releasePrincipal("ann");
    CHECK(store.read("ann", *annFile, 0, 1).error() == FileError::NotFound);
    CHECK(store.finish("ann", *pending).error() == FileError::NotFound);
    CHECK(store.read("bob", *bobFile, 0, 1)->bytes == "b");
    CHECK(store.append("bob", *bobUpload, 0, "y").has_value());

    // The principal's share is free again, and what it files from now on is kept.
    auto const after = store.issue("ann", info(0), "0123456789");
    REQUIRE(after.has_value());
    store.releasePrincipal("nobody");
    CHECK(store.read("ann", *after, 0, 10)->bytes == "0123456789");
}

namespace {

/// A store that holds nothing and throws when told a principal's last session closed, counting how often it was.
class ThrowingReleaseStore final : public morph::ui::IFileStore {
public:
    [[nodiscard]] std::expected<std::string, FileError> begin(std::string const& /*principal*/,
                                                              FileInfo /*info*/) override {
        return std::unexpected(FileError::NotFound);
    }

    [[nodiscard]] std::expected<std::size_t, FileError> append(std::string const& /*principal*/,
                                                               std::string const& /*upload*/, std::size_t /*offset*/,
                                                               std::string_view /*bytes*/) override {
        return std::unexpected(FileError::NotFound);
    }

    [[nodiscard]] std::expected<std::string, FileError> finish(std::string const& /*principal*/,
                                                               std::string const& /*upload*/) override {
        return std::unexpected(FileError::NotFound);
    }

    [[nodiscard]] std::expected<std::string, FileError> issue(std::string const& /*principal*/, FileInfo /*info*/,
                                                              std::string /*bytes*/) override {
        return std::unexpected(FileError::NotFound);
    }

    [[nodiscard]] std::expected<morph::ui::FileSlice, FileError> read(std::string const& /*principal*/,
                                                                      std::string const& /*ref*/,
                                                                      std::size_t /*offset*/,
                                                                      std::size_t /*length*/) override {
        return std::unexpected(FileError::NotFound);
    }

    void releasePrincipal(std::string const& principal) override {
        released.push_back(principal);
        if (released.size() == 1) {
            throw std::runtime_error{"the disk is gone"};
        }
        throw 42;  // NOLINT(hicpp-exception-baseclass): a host may throw anything
    }

    std::vector<std::string> released;
};

/// Has @p principal speak on connection @p cid of @p service, as the server would hand it the request.
void speak(morph::ui::UiService& service, morph::backend::ConnectionId cid, std::string principal) {
    morph::wire::Envelope request;
    request.kind = std::string{morph::ui::kCatalogKind};
    request.session.principal = std::move(principal);
    morph::backend::ConnectionFacts facts{.events = false, .cid = cid};
    CHECK(morph::wire::decode(service.handle(request, *uiservice::authorizer(), facts)).kind == "ok");
}

}  // namespace

// Mutation: let the store's throw out of the release (the close throws), or end the session only after the store
// returns (the second release never comes).
TEST_CASE("UiService logs and drops what a store throws when a principal's last session closes", "[ui][files]") {
    auto const store = std::make_shared<ThrowingReleaseStore>();
    morph::ui::UiService service{uiservice::bundle(), morph::model::detail::defaultDispatcher(), store};
    speak(service, 1, "tech");
    CHECK_NOTHROW(service.connectionClosed(1));
    CHECK_NOTHROW(service.connectionClosed(1));  // a second close of the same connection ends nothing
    speak(service, 2, "tech");
    speak(service, 2, "lab");  // the change of principal ends tech's session; the request is still answered
    CHECK_NOTHROW(service.connectionClosed(2));
    CHECK(store->released == std::vector<std::string>{"tech", "tech", "lab"});
}

TEST_CASE("MemoryFileStore keeps a file under its key until it is dropped by that key", "[ui][files]") {
    MemoryFileStore store{{.maxFileBytes = 10, .maxBytesPerPrincipal = 15, .maxFilesPerPrincipal = 2}};
    CHECK(store.keepsFiles());
    FileInfo const info{.name = "a.csv", .type = "text/csv"};
    auto const first = store.keep("ann", "job:1", info, "0123456789");
    REQUIRE(first);
    CHECK(store.read("ann", *first, 0, 100)->info.size == 10);
    CHECK_FALSE(store.read("bob", *first, 0, 100));

    // Neither the end of its principal's sessions nor its reference drops it.
    store.releasePrincipal("ann");
    store.discard("ann", *first);
    CHECK(store.read("ann", *first, 0, 100));

    // The same key replaces it, and what it held before does not count for the quota.
    auto const second = store.keep("ann", "job:1", info, "abcdefghij");
    REQUIRE(second);
    CHECK(*second != *first);
    CHECK(store.read("ann", *first, 0, 100).error() == FileError::NotFound);
    CHECK(store.read("ann", *second, 0, 100)->bytes == "abcdefghij");
    // A refused one leaves what the key named.
    CHECK(store.keep("ann", "job:1", info, "0123456789a").error() == FileError::TooLarge);
    CHECK(store.keep("ann", "job:1", {.name = std::string(1025, 'n')}, "x").error() == FileError::TooLarge);
    CHECK(store.read("ann", *second, 0, 100));

    // It counts for its principal: 10 of 15 bytes, and one of two files.
    CHECK(store.issue("ann", info, "123456").error() == FileError::OverQuota);
    CHECK(store.keep("ann", "job:2", info, "123456").error() == FileError::OverQuota);
    REQUIRE(store.keep("ann", "job:2", info, "12345"));
    CHECK(store.keep("ann", "job:3", info, "").error() == FileError::OverQuota);
    CHECK(store.keep("ann", "job:2", info, "1234"));

    // Keys are each principal's own.
    auto const bobs = store.keep("bob", "job:1", info, "x");
    REQUIRE(bobs);
    store.discardKept("ann", "job:1");
    store.discardKept("ann", "job:unknown");
    CHECK_FALSE(store.read("ann", *second, 0, 100));
    CHECK(store.read("bob", *bobs, 0, 100));
    CHECK(store.keep("ann", "job:3", info, "0123456789"));
}

// Mutation: take the limit off the clock's time without saturating (the cutoff wraps into the future, and every upload
// is gone before its first chunk).
TEST_CASE("MemoryFileStore: an upload limit past the clock's range never expires an upload", "[ui][files]") {
    MemoryFileStore store{MemoryFileStoreOptions{
        .maxFileBytes = 10, .maxBytesPerPrincipal = 15, .uploadTtl = std::chrono::seconds::max(), .clock = {}}};
    auto const upload = store.begin("ann", info(2));
    REQUIRE(upload.has_value());
    CHECK(store.append("ann", *upload, 0, "ab").has_value());
    CHECK(store.finish("ann", *upload).has_value());
}
