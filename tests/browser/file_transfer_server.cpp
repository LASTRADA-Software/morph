// SPDX-License-Identifier: Apache-2.0
//
// file_transfer_server: the server side of the browser's file transfer test (file_transfer.mjs). It serves one screen
// over a Qt WebSocket: a file picker, an upload of the picked file in chunks with its progress, and a download of a
// report the server writes about what it received, under a name the screen suggests. `--port N` (default 0: any free
// port); the line `file_transfer_server: ws://127.0.0.1:<port>` on stdout says where it listens.
//
// The report is what the browser test reads back: the uploaded file's name, its size, the number of chunks it came in
// and its 64-bit FNV-1a hash, so one downloaded file proves the bytes crossed both ways intact.

#include <QCoreApplication>
#include <QStringList>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <format>
#include <iostream>
#include <map>
#include <memory>
#include <morph/core/bridge.hpp>
#include <morph/core/effects.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/remote.hpp>
#include <morph/qt/qt_websocket_server.hpp>
#include <morph/ui/author.hpp>
#include <morph/ui/file_store.hpp>
#include <morph/ui/service.hpp>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace browser_test {

/// The screen's id.
inline constexpr std::string_view kScreen = "browser.files";

/// Receives an uploaded file: `upload` adds its reference as `file`.
struct ReceiveFile {
    std::string file;
};

/// What the server received, and the reference of the report it wrote about it.
struct Received {
    std::string report;
    std::string name;
    std::int64_t bytes = 0;
    std::int64_t chunks = 0;
};

namespace {

/// A memory store that counts the chunks of each upload, so the report can say how many the file came in.
class CountingFileStore final : public morph::ui::IFileStore {
public:
    std::expected<std::string, morph::ui::FileError> begin(std::string const& principal,
                                                           morph::ui::FileInfo info) override {
        return _store.begin(principal, std::move(info));
    }

    std::expected<std::size_t, morph::ui::FileError> append(std::string const& principal, std::string const& upload,
                                                            std::size_t offset, std::string_view bytes) override {
        auto appended = _store.append(principal, upload, offset, bytes);
        if (appended) {
            std::scoped_lock const lock{_mutex};
            ++_chunksByUpload[upload];
        }
        return appended;
    }

    std::expected<std::string, morph::ui::FileError> finish(std::string const& principal,
                                                            std::string const& upload) override {
        auto ref = _store.finish(principal, upload);
        std::scoped_lock const lock{_mutex};
        auto const node = _chunksByUpload.extract(upload);
        if (ref) {
            _filed[*ref] = Filed{.principal = principal, .chunks = node.empty() ? 0 : node.mapped()};
        }
        return ref;
    }

    std::expected<std::string, morph::ui::FileError> issue(std::string const& principal, morph::ui::FileInfo info,
                                                           std::string bytes) override {
        return _store.issue(principal, std::move(info), std::move(bytes));
    }

    std::expected<morph::ui::FileSlice, morph::ui::FileError> read(std::string const& principal,
                                                                   std::string const& ref, std::size_t offset,
                                                                   std::size_t length) override {
        return _store.read(principal, ref, offset, length);
    }

    /// An uploaded file: who uploaded it, and in how many chunks.
    struct Filed {
        std::string principal;
        std::int64_t chunks = 0;
    };

    /// @return What is known of the uploaded file @p ref, or nothing for a reference no upload filed.
    [[nodiscard]] std::expected<Filed, std::string> filed(std::string const& ref) const {
        std::scoped_lock const lock{_mutex};
        auto const found = _filed.find(ref);
        if (found == _filed.end()) {
            return std::unexpected("no upload filed " + ref);
        }
        return found->second;
    }

private:
    morph::ui::MemoryFileStore _store;
    mutable std::mutex _mutex;
    std::map<std::string, std::int64_t> _chunksByUpload;
    std::map<std::string, Filed> _filed;
};

/// The store the service and the model share; set once, before the server listens.
std::shared_ptr<CountingFileStore>& store() {
    static std::shared_ptr<CountingFileStore> shared;
    return shared;
}

/// 64-bit FNV-1a: small enough for the browser test to compute again in a few lines.
std::uint64_t fnv1a(std::string_view bytes) {
    std::uint64_t hash = 0xcbf29ce484222325ULL;
    for (char const byte : bytes) {
        hash ^= static_cast<unsigned char>(byte);
        hash *= 0x100000001b3ULL;
    }
    return hash;
}

}  // namespace

/// Reads an uploaded file whole and issues a report about it.
struct FilesModel {
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static): the bridge calls an action on a model instance.
    [[nodiscard]] Received execute(ReceiveFile const& action) const {
        auto const& files = store();
        auto const filed = files->filed(action.file);
        if (!filed) {
            throw std::runtime_error(filed.error());
        }
        std::string bytes;
        std::string name;
        for (std::size_t offset = 0;;) {
            auto slice = files->read(filed->principal, action.file, offset, morph::ui::kMaxFileChunkBytes);
            if (!slice) {
                throw std::runtime_error(std::string{"cannot read the upload: "} +
                                         std::string{morph::ui::fileErrorText(slice.error())});
            }
            name = slice->info.name;
            bytes += slice->bytes;
            offset += slice->bytes.size();
            if (slice->bytes.empty() || offset >= slice->info.size) {
                break;
            }
        }
        std::string const report = std::format("name={}\nbytes={}\nchunks={}\nfnv1a={:016x}\n", name, bytes.size(),
                                               filed->chunks, fnv1a(bytes));
        auto ref =
            files->issue(filed->principal, morph::ui::FileInfo{.name = "report.txt", .type = "text/plain"}, report);
        if (!ref) {
            throw std::runtime_error(std::string{"cannot issue the report: "} +
                                     std::string{morph::ui::fileErrorText(ref.error())});
        }
        return Received{.report = *ref,
                        .name = name + ".report.txt",
                        .bytes = static_cast<std::int64_t>(bytes.size()),
                        .chunks = filed->chunks};
    }
};

}  // namespace browser_test

BRIDGE_REGISTER_MODEL(browser_test::FilesModel, "BrowserTest_Files")
BRIDGE_REGISTER_ACTION(browser_test::FilesModel, browser_test::ReceiveFile, "BrowserTest_ReceiveFile")
BRIDGE_REGISTER_EFFECTS(browser_test::ReceiveFile, ::morph::effects::none)

namespace browser_test {

namespace ui = morph::ui::author;

namespace {

/// Pick, upload, download: each step's outcome is a text, which the page's accessibility layer shows the test.
ui::Screen filesScreen() {
    return ui::screen(std::string{kScreen}, [](ui::Scope& screen) {
        screen.title("Files");
        auto model = screen.model<FilesModel>("files");
        auto picked = screen.state<std::string>("picked");
        auto receive = screen.mutation<ReceiveFile>("receive", model);
        auto received = receive.result();
        auto progress = ui::ref("send.progress");
        return ui::column(
            {ui::filePicker({.label = "File", .onPick = ui::set(picked, ui::event())}).testId("file"),
             ui::text({.text = ui::format("Picked {0}", {picked})}).testId("picked"),
             ui::button({.label = "Upload", .onClick = ui::upload(picked, receive, {.transfer = "send"})})
                 .testId("upload"),
             ui::progress(progress, "Upload progress"),
             ui::text({.text = ui::format("Sent {0}", {progress})}).testId("sent"),
             ui::text({.text = ui::format("Received {0} bytes in {1} chunks",
                                          {received.at(&Received::bytes), received.at(&Received::chunks)})})
                 .testId("received"),
             ui::button({.label = "Download report",
                         .onClick = ui::downloadToFile(received.at(&Received::report), received.at(&Received::name))})
                 .testId("download"),
             ui::text({.text = ui::concat({"Upload error: ", receive.error()})}).testId("error")},
            {.gap = 2});
    });
}

std::expected<std::shared_ptr<morph::ui::ServedBundle const>, morph::ui::Refusal> bundle() {
    ui::ScreenRegistry screens;
    auto registered = screens.add(filesScreen());
    if (!registered) {
        return std::unexpected(std::move(registered.error()));
    }
    morph::ui::UiRegistry served{morph::ui::ApplicationInfo{.id = "browser-files", .version = "1.0"},
                                 screens.catalog()};
    morph::ui::CatalogEntry entry;
    entry.id = std::string{kScreen};
    entry.title = "Files";
    if (auto added = served.addScreen(std::move(entry), (*registered)->text); !added) {
        return std::unexpected(std::move(added.error()));
    }
    return served.build();
}

}  // namespace

}  // namespace browser_test

int main(int argc, char** argv) {
    try {
        QCoreApplication const app{argc, argv};
        std::uint16_t port = 0;
        QStringList const args = QCoreApplication::arguments();
        for (qsizetype index = 1; index + 1 < args.size(); ++index) {
            if (args.at(index) == "--port") {
                port = static_cast<std::uint16_t>(args.at(index + 1).toUInt());
            }
        }
        auto bundle = browser_test::bundle();
        if (!bundle) {
            std::cerr << "file_transfer_server: " << bundle.error().message() << '\n';
            return 1;
        }
        browser_test::store() = std::make_shared<browser_test::CountingFileStore>();
        morph::exec::ThreadPoolExecutor workers{2};
        morph::backend::ServerConfig config;
        config.services.push_back(std::make_shared<morph::ui::UiService>(
            *bundle, morph::model::detail::defaultDispatcher(), browser_test::store()));
        auto server = std::make_shared<morph::backend::RemoteServer>(workers, config);
        morph::qt::QtWebSocketServer socket{*server, port};
        if (!socket.listen()) {
            std::cerr << "file_transfer_server: cannot listen on port " << port << '\n';
            return 1;
        }
        std::cout << "file_transfer_server: ws://127.0.0.1:" << socket.port() << '\n' << std::flush;
        return QCoreApplication::exec();
    } catch (std::exception const& error) {
        std::cerr << "file_transfer_server: " << error.what() << '\n';
        return 1;
    }
}
