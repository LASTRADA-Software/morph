// SPDX-License-Identifier: Apache-2.0

// The file side channel (`ui-file`, spec 6 §18), end to end through a RemoteServer: an upload in chunks authorised
// as the mutation that will reference it, and a download authorised by the principal-bound reference.

#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <morph/core/executor.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/remote.hpp>
#include <morph/core/wire.hpp>
#include <morph/session/session.hpp>
#include <morph/session/session_auth.hpp>
#include <morph/ui/bundle.hpp>
#include <morph/ui/file_store.hpp>
#include <morph/ui/service.hpp>
#include <morph/ui/service_client.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui_service_support.hpp"

using morph::ui::DownloadedFile;
using morph::ui::FileInfo;
using morph::ui::FileTransfer;
using morph::wire::Envelope;

namespace {

morph::session::Context as(std::string principal) {
    morph::session::Context session;
    session.token = std::move(principal);
    return session;
}

/// A store that forwards every call to a `MemoryFileStore` and leaves the release of a principal's files to the
/// interface's default.
class ForwardingStore final : public morph::ui::IFileStore {
public:
    explicit ForwardingStore(std::shared_ptr<morph::ui::MemoryFileStore> inner) : _inner{std::move(inner)} {}

    [[nodiscard]] std::expected<std::string, morph::ui::FileError> begin(std::string const& principal,
                                                                         FileInfo info) override {
        return _inner->begin(principal, std::move(info));
    }

    [[nodiscard]] std::expected<std::size_t, morph::ui::FileError> append(std::string const& principal,
                                                                          std::string const& upload,
                                                                          std::size_t offset,
                                                                          std::string_view bytes) override {
        return _inner->append(principal, upload, offset, bytes);
    }

    [[nodiscard]] std::expected<std::string, morph::ui::FileError> finish(std::string const& principal,
                                                                          std::string const& upload) override {
        return _inner->finish(principal, upload);
    }

    [[nodiscard]] std::expected<std::string, morph::ui::FileError> issue(std::string const& principal, FileInfo info,
                                                                         std::string bytes) override {
        return _inner->issue(principal, std::move(info), std::move(bytes));
    }

    [[nodiscard]] std::expected<morph::ui::FileSlice, morph::ui::FileError> read(std::string const& principal,
                                                                                 std::string const& ref,
                                                                                 std::size_t offset,
                                                                                 std::size_t length) override {
        return _inner->read(principal, ref, offset, length);
    }

private:
    std::shared_ptr<morph::ui::MemoryFileStore> _inner;
};

/// Which store the UI service of a `Harness` is built with.
enum class Store : std::uint8_t {
    Memory,      ///< `Harness::store` itself.
    Forwarding,  ///< A `ForwardingStore` over `Harness::store`.
    None,        ///< No store: `ui-file` is not served.
};

/// A server with the UI service and a file store, and a synchronous transport that counts what it carries.
struct Harness {
    explicit Harness(Store kind = Store::Memory) {
        std::shared_ptr<morph::ui::IFileStore> files;
        if (kind == Store::Memory) {
            files = store;
        } else if (kind == Store::Forwarding) {
            files = std::make_shared<ForwardingStore>(store);
        }
        morph::backend::ServerConfig config;
        config.services.push_back(std::make_shared<morph::ui::UiService>(uiservice::bundle(), dispatcher, files));
        server = std::make_shared<morph::backend::RemoteServer>(pool, uiservice::authorizer(), config, dispatcher,
                                                                registry);
    }

    [[nodiscard]] morph::ui::Exchange exchange(morph::backend::ConnectionId cid = 0) {
        return [this, cid](Envelope const& request, std::function<void(morph::ui::ExchangeReply)> const& done) {
            ++exchanges;
            done(morph::wire::decode(server->handleInline(morph::wire::encode(request), cid)));
        };
    }

    /// Opens a connection and has @p principal speak on it once, which opens a session of that principal.
    [[nodiscard]] morph::backend::ConnectionId session(std::string principal) const {
        morph::backend::ConnectionId const cid = server->openConnection();
        speak(cid, std::move(principal));
        return cid;
    }

    /// Sends a `ui-catalog` as @p principal on @p cid.
    void speak(morph::backend::ConnectionId cid, std::string principal) const {
        Envelope request;
        request.kind = std::string{morph::ui::kCatalogKind};
        request.callId = 4;
        request.session = as(std::move(principal));
        REQUIRE(morph::wire::decode(server->handleInline(morph::wire::encode(request), cid)).kind == "ok");
    }

    /// Closes @p cid; the server strand has run the close by the time this returns.
    void close(morph::backend::ConnectionId cid) const {
        server->closeConnection(cid);
        static_cast<void>(server->handleInline(morph::wire::encode(Envelope{})));
    }

    [[nodiscard]] Envelope send(std::string principal, std::string body) {
        Envelope request;
        request.kind = std::string{morph::ui::kFileKind};
        request.callId = 3;
        request.session = as(std::move(principal));
        request.body = std::move(body);
        return morph::wire::decode(server->handleInline(morph::wire::encode(request)));
    }

    morph::model::detail::ActionDispatcher dispatcher;
    morph::model::detail::ModelRegistryFactory registry;
    morph::exec::ThreadPoolExecutor pool{2};
    std::shared_ptr<morph::ui::MemoryFileStore> store = std::make_shared<morph::ui::MemoryFileStore>();
    std::shared_ptr<morph::backend::RemoteServer> server;
    int exchanges = 0;
};

std::string pattern(std::size_t size) {
    std::string bytes(size, '\0');
    for (std::size_t i = 0; i < size; ++i) {
        bytes[i] = static_cast<char>(i % 251);
    }
    return bytes;
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters): the principal, then what it moves.
std::expected<std::string, std::string> upload(Harness& harness, std::string const& principal,
                                               std::string const& bytes, std::string const& action,
                                               std::vector<double>* progress = nullptr,
                                               morph::backend::ConnectionId cid = 0) {
    FileTransfer const transfer{harness.exchange(cid), as(principal)};
    std::optional<std::expected<std::string, std::string>> result;
    transfer.upload(
        FileInfo{.name = "scan.bin", .type = "application/octet-stream", .size = 0}, bytes, "Lims_Sample", action,
        [progress](double fraction) {
            if (progress != nullptr) {
                progress->push_back(fraction);
            }
        },
        [&result](std::expected<std::string, std::string> done) { result = std::move(done); });
    REQUIRE(result.has_value());
    return *result;
}

std::expected<DownloadedFile, std::string> download(Harness& harness, std::string const& principal,
                                                    std::string const& ref, morph::backend::ConnectionId cid = 0) {
    FileTransfer const transfer{harness.exchange(cid), as(principal)};
    std::optional<std::expected<DownloadedFile, std::string>> result;
    transfer.download(ref, {},
                      [&result](std::expected<DownloadedFile, std::string> done) { result = std::move(done); });
    REQUIRE(result.has_value());
    return *result;
}

// NOLINTEND(bugprone-easily-swappable-parameters)

}  // namespace

// Mutation: send the whole file in one chunk (three exchanges, one progress report).
TEST_CASE("ui-file uploads in chunks with progress, and the uploader downloads the same bytes",
          "[ui-service][files]") {
    Harness harness;
    std::string const bytes = pattern((2 * morph::ui::kMaxFileChunkBytes) + 1000);
    std::vector<double> progress;
    auto const ref = upload(harness, "tech", bytes, "Lims_Attach", &progress);
    REQUIRE(ref.has_value());
    CHECK(harness.exchanges == 5);  // begin, three chunks, end
    REQUIRE(progress.size() == 3);
    CHECK(progress.front() > 0.0);
    CHECK(progress.back() == 1.0);

    harness.exchanges = 0;
    auto const file = download(harness, "tech", *ref);
    REQUIRE(file.has_value());
    CHECK(file->bytes == bytes);
    CHECK(file->name == "scan.bin");
    CHECK(file->type == "application/octet-stream");
    CHECK(harness.exchanges == 3);

    auto const empty = upload(harness, "tech", std::string{}, "Lims_Attach");
    REQUIRE(empty.has_value());
    CHECK(download(harness, "tech", *empty)->bytes.empty());
}

// Mutation: skip the action's authorisation at begin (the denied upload gets a reference).
TEST_CASE("ui-file authorises an upload as its mutation, and a download by its reference", "[ui-service][files]") {
    Harness harness;
    auto const denied = upload(harness, "tech", "x", "Lims_Verify");  // tech may not run Lims_Verify
    REQUIRE_FALSE(denied.has_value());
    CHECK(denied.error() == "unauthorized");

    auto const ref = upload(harness, "tech", "secret", "Lims_Attach");
    REQUIRE(ref.has_value());
    auto const other = download(harness, "lab", *ref);
    REQUIRE_FALSE(other.has_value());
    CHECK(other.error() == "not found");  // as for a reference that does not exist
    CHECK(download(harness, "tech", "file:00000000000000000000000000000000").error() == "not found");

    // A reference the application issued for a principal is that principal's to read.
    auto const issued = harness.store->issue("lab", FileInfo{.name = "r.csv", .type = "text/csv", .size = 0}, "a,b");
    REQUIRE(issued.has_value());
    CHECK(download(harness, "lab", *issued)->bytes == "a,b");
    CHECK_FALSE(download(harness, "tech", *issued).has_value());
}

TEST_CASE("ui-file refuses a chunk out of order, a malformed request, and is not served without a store",
          "[ui-service][files]") {
    Harness harness;
    Envelope const begun = harness.send(
        "tech", R"({"op":"begin","name":"a","type":"b","size":4,"model":"Lims_Sample","action":"Lims_Attach"})");
    REQUIRE(begun.kind == "ok");
    auto const reply = morph::ui::parseFileReply(begun.body);
    REQUIRE((reply && reply->upload));
    std::string const data = morph::session::detail::base64UrlEncode("ab");
    Envelope const wrong = harness.send(
        "tech", R"({"op":"chunk","upload":")" + *reply->upload + R"(","offset":2,"data":")" + data + "\"}");
    CHECK(wrong.kind == "err");
    CHECK(wrong.message == "bad offset");
    CHECK(harness.send("tech", R"({"op":"steal"})").kind == "err");
    CHECK(harness.send("tech", R"({"op":"begin","size":1})").message == "ui-file begin names no model and action");

    Harness const without{Store::None};
    CHECK_FALSE(morph::ui::UiService{uiservice::bundle()}.serves("ui-file"));
}

namespace {

/// An exchange that answers each request with the next scripted reply, and records the requests' bodies.
struct ScriptedExchange {
    std::vector<morph::ui::ExchangeReply> replies;
    std::vector<std::string> requests;

    [[nodiscard]] morph::ui::Exchange exchange() {
        return [this](Envelope const& request, std::function<void(morph::ui::ExchangeReply)> const& done) {
            if (request.body.contains(R"("op":"abort")")) {  // a failed upload is given up, whatever answers that
                done(Envelope{});
                return;
            }
            requests.push_back(request.body);
            REQUIRE(requests.size() <= replies.size());
            done(replies.at(requests.size() - 1));
        };
    }
};

morph::ui::ExchangeReply ok(std::string body) {
    Envelope reply;
    reply.kind = "ok";
    reply.body = std::move(body);
    return reply;
}

morph::ui::ExchangeReply err(std::string message) {
    Envelope reply;
    reply.kind = "err";
    reply.message = std::move(message);
    return reply;
}

std::string uploadOutcome(std::vector<morph::ui::ExchangeReply> replies) {
    ScriptedExchange script{.replies = std::move(replies), .requests = {}};
    FileTransfer const transfer{script.exchange(), morph::session::Context{}};
    std::optional<std::expected<std::string, std::string>> outcome;
    transfer.upload(morph::ui::FileInfo{.name = "a.csv", .type = "text/csv", .size = 3}, "abc", "M", "A", {},
                    [&](std::expected<std::string, std::string> result) { outcome = std::move(result); });
    REQUIRE(outcome.has_value());
    return outcome->has_value() ? "ref " + **outcome : "error " + outcome->error();
}

std::string downloadOutcome(std::vector<morph::ui::ExchangeReply> replies) {
    ScriptedExchange script{.replies = std::move(replies), .requests = {}};
    FileTransfer const transfer{script.exchange(), morph::session::Context{}};
    std::optional<std::expected<morph::ui::DownloadedFile, std::string>> outcome;
    std::vector<double> progress;
    transfer.download(
        "ref-1", [&](double fraction) { progress.push_back(fraction); },
        [&](std::expected<morph::ui::DownloadedFile, std::string> result) { outcome = std::move(result); });
    REQUIRE(outcome.has_value());
    return outcome->has_value() ? "file " + (*outcome)->bytes + " " + std::to_string(progress.size())
                                : "error " + outcome->error();
}

}  // namespace

// Mutation: take a refused or malformed ui-file reply as success (the upload answers a reference).
TEST_CASE("FileTransfer: an upload fails with the transport's, the server's or the reply's reason", "[ui][file]") {
    CHECK(uploadOutcome({std::unexpected(std::string{"no route"})}) == "error the request was not delivered");
    CHECK(uploadOutcome({err("denied")}) == "error denied");
    CHECK(uploadOutcome({ok("{}")}) == "error the ui-file begin reply has no upload id");
    CHECK(uploadOutcome({ok(R"({"upload":"u1"})"), ok("{}")}) == "error the ui-file chunk reply has no count");
    CHECK(uploadOutcome({ok(R"({"upload":"u1"})"), std::unexpected(std::string{"lost"})}) ==
          "error the request was not delivered");
    CHECK(uploadOutcome({ok(R"({"upload":"u1"})"), ok(R"({"received":3})"), ok("{}")}) ==
          "error the ui-file end reply has no reference");
    CHECK(uploadOutcome({ok(R"({"upload":"u1"})"), ok(R"({"received":3})"), err("full")}) == "error full");
    CHECK(uploadOutcome({ok(R"({"upload":"u1"})"), ok(R"({"received":3})"), ok(R"({"ref":"r9"})")}) == "ref r9");
}

// Mutation: report no progress for a read that carries a total, or take a refused read as an empty file.
TEST_CASE("FileTransfer: a download reports progress per chunk and fails with the reply's reason", "[ui][file]") {
    CHECK(downloadOutcome({ok(R"({"data":"YWJj","total":3,"name":"a.csv"})")}) == "file abc 1");
    CHECK(downloadOutcome({ok(R"({"data":"YWJj","total":0})")}) == "file abc 0");
    CHECK(downloadOutcome({std::unexpected(std::string{"gone"})}) == "error the request was not delivered");
    CHECK(downloadOutcome({ok(R"({"total":3})")}) == "error the ui-file read reply is malformed");
}

// Mutation: accept an empty exchange (the first transfer calls an empty function).
TEST_CASE("FileTransfer refuses an empty exchange", "[ui][file]") {
    CHECK_THROWS_AS((FileTransfer{morph::ui::Exchange{}, morph::session::Context{}}), std::invalid_argument);
}

// Mutation: append a chunk whose data is not base64url or is over the chunk bound, or answer a store refusal of
// begin or end as success.
TEST_CASE("ui-file refuses chunk data that does not decode or is too long, and passes the store's refusals on",
          "[ui-service][files]") {
    Harness harness;
    CHECK(harness
              .send("tech", R"({"op":"begin","name":"a","type":"b","size":999999999999,"model":"Lims_Sample",)"
                            R"("action":"Lims_Attach"})")
              .message == "too large");
    Envelope const begun = harness.send(
        "tech", R"({"op":"begin","name":"a","type":"b","size":4,"model":"Lims_Sample","action":"Lims_Attach"})");
    REQUIRE(begun.kind == "ok");
    auto const reply = morph::ui::parseFileReply(begun.body);
    REQUIRE((reply && reply->upload));
    std::string const chunk = R"({"op":"chunk","upload":")" + *reply->upload + R"(","offset":0,"data":")";
    CHECK(harness.send("tech", chunk + "@@@\"}").message == "ui-file chunk data is not base64url");
    std::string const tooLong =
        morph::session::detail::base64UrlEncode(std::string(morph::ui::kMaxFileChunkBytes + 1, 'x'));
    CHECK(harness.send("tech", chunk + tooLong + "\"}").message.starts_with("ui-file chunk is longer than"));
    CHECK(harness.send("tech", R"({"op":"end","upload":")" + *reply->upload + "\"}").message == "incomplete");
}

namespace {

/// Files a small report for @p principal, as an application issues one.
std::string issued(Harness& harness, std::string const& principal) {
    auto ref = harness.store->issue(principal, FileInfo{.name = "r.csv", .type = "text/csv", .size = 0}, "a,b");
    REQUIRE(ref.has_value());
    return *ref;
}

/// What a download of @p ref as @p principal on @p cid gets: its bytes, or `error ` and the reason.
std::string fetched(Harness& harness, std::string const& principal, std::string const& ref,
                    morph::backend::ConnectionId cid) {
    auto const file = download(harness, principal, ref, cid);
    return file.has_value() ? file->bytes : "error " + file.error();
}

/// Whether @p principal's file @p ref is gone from the store.
bool gone(Harness const& harness, std::string const& principal, std::string const& ref) {
    return harness.store->read(principal, ref, 0, 3) == std::unexpected(morph::ui::FileError::NotFound);
}

}  // namespace

// Mutation: release a principal's files when any of its sessions closes (the file is gone while the second session
// lives), or never release them (the file is still there after the last close).
TEST_CASE("ui-file keeps a principal's files while one of its sessions is open, and frees them after the last closes",
          "[ui-service][files]") {
    Harness harness;
    auto const first = harness.session("tech");
    auto const second = harness.session("tech");
    auto const uploaded = upload(harness, "tech", "scan", "Lims_Attach", nullptr, first);
    REQUIRE(uploaded.has_value());
    std::string const report = issued(harness, "tech");

    harness.close(first);
    CHECK(fetched(harness, "tech", *uploaded, second) == "scan");
    CHECK(fetched(harness, "tech", report, second) == "a,b");

    harness.close(second);
    auto const later = harness.session("tech");
    CHECK(fetched(harness, "tech", *uploaded, later) == "error not found");  // as a reference that never existed
    CHECK(fetched(harness, "tech", report, later) == "error not found");

    // The principal's next session starts a new count: what it files lives until that session closes.
    std::string const next = issued(harness, "tech");
    CHECK(fetched(harness, "tech", next, later) == "a,b");
    harness.close(later);
    CHECK(gone(harness, "tech", next));
}

// Mutation: release every principal's files at a close (lab's file is gone), or count sessions without the principal
// (closing tech's only session leaves lab's open count at one and frees nothing).
TEST_CASE("ui-file frees only the files of the principal whose last session closed", "[ui-service][files]") {
    Harness harness;
    auto const tech = harness.session("tech");
    auto const lab = harness.session("lab");
    std::string const techFile = issued(harness, "tech");
    std::string const labFile = issued(harness, "lab");
    auto const silent = harness.server->openConnection();  // opened, never speaks: not a session

    harness.close(silent);
    CHECK(!gone(harness, "tech", techFile));

    harness.close(tech);
    CHECK(gone(harness, "tech", techFile));
    CHECK(fetched(harness, "lab", labFile, lab) == "a,b");

    harness.close(lab);
    CHECK(gone(harness, "lab", labFile));
}

// Mutation: hand a request on a closed connection to the service under that connection's id (the late request opens
// a session no close will end, and the principal's files outlive its last real session).
TEST_CASE("ui-file: a request on a connection already closed opens no session that outlives it",
          "[ui-service][files]") {
    Harness harness;
    auto const closed = harness.session("tech");
    harness.close(closed);
    harness.speak(closed, "tech");  // a late request on the closed connection is still answered

    auto const later = harness.session("tech");
    std::string const file = issued(harness, "tech");
    harness.close(later);
    CHECK(gone(harness, "tech", file));
}

// Mutation: keep counting a connection under the principal it first spoke as (tech's file outlives its last
// session), or release at a close the connection that changed principal (lab's file is gone while lab speaks).
TEST_CASE("ui-file moves a connection whose principal changes to the new principal's sessions",
          "[ui-service][files]") {
    Harness harness;
    auto const cid = harness.session("tech");
    std::string const techFile = issued(harness, "tech");
    std::string const labFile = issued(harness, "lab");
    auto const lab = harness.session("lab");

    harness.speak(cid, "lab");
    CHECK(gone(harness, "tech", techFile));

    harness.close(lab);
    CHECK(fetched(harness, "lab", labFile, cid) == "a,b");
    harness.close(cid);
    CHECK(gone(harness, "lab", labFile));
}

// Mutation: free the files in the service rather than through the store (a store that keeps them loses them).
TEST_CASE("ui-file leaves the files of a store that does not release a principal's", "[ui-service][files]") {
    Harness harness{Store::Forwarding};
    auto const cid = harness.session("tech");
    auto const uploaded = upload(harness, "tech", "scan", "Lims_Attach", nullptr, cid);
    REQUIRE(uploaded.has_value());
    harness.close(cid);

    auto const later = harness.session("tech");
    CHECK(fetched(harness, "tech", *uploaded, later) == "scan");
}
