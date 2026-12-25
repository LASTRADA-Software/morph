// SPDX-License-Identifier: Apache-2.0

#include <catch2/catch_test_macros.hpp>
#include <expected>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <morph/client/browser_files.hpp>
#include <morph/client/shell.hpp>
#include <morph/client/source.hpp>
#include <morph/ui/interpreter.hpp>
#include <morph/ui/service_client.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <testkit/fake_app_context.hpp>
#include <testkit/wait.hpp>
#include <utility>
#include <vector>

#ifdef __linux__
#include <sys/resource.h>

#include <csignal>
#endif

#include "probe_app.hpp"

namespace client = morph::client;
namespace ui = morph::ui;
using morph::examples::testing::FakeAppContext;
using morph::examples::testing::pumpUntil;

namespace {

std::optional<client::SignedIn> anyone(ui::Value const& /*reply*/) { return client::SignedIn{.principal = "ada"}; }

/// A host over a local source, the table the browser's files are in, and what the browser was asked to save.
struct Fixture {
    client::LocalSource source{probe::app(), client::LocalSetup{}};
    client::ApplicationHost host{source, &anyone, std::filesystem::temp_directory_path() / "morph-browser-files-none",
                                 [](client::SignedIn const&) {}, [] {}};
    std::shared_ptr<client::BrowserFileTable> table = std::make_shared<client::BrowserFileTable>();
    std::vector<client::BrowserFile> saved;

    Fixture() {
        host.setBrowserFiles(table);
        host.setBrowserSaver([this](client::BrowserFile const& file) { saved.push_back(file); });
    }

    /// Reads a file command's file as `readFile` does.
    std::expected<ui::InlineFile, std::string> read(ui::Value const& file, std::size_t cap = 1024) {
        std::optional<std::expected<ui::InlineFile, std::string>> result;
        bool const taken = host.readFile(
            file, cap, [&result](std::expected<ui::InlineFile, std::string> got) { result = std::move(got); });
        REQUIRE(taken);
        REQUIRE(result.has_value());
        return *std::move(result);
    }
};

}  // namespace

TEST_CASE("browser files: a token names no path, is never given twice, and stands for what was added",
          "[client][browser-files]") {
    client::BrowserFileTable table;
    std::string const first = table.add({.name = "a.csv", .mediaType = "text/csv", .bytes = "1,2"});
    std::string const second = table.add({.name = "a.csv", .mediaType = "text/csv", .bytes = "3,4"});
    CHECK(first != second);
    CHECK(client::isBrowserFileToken(first));
    CHECK(first.starts_with(client::kBrowserFileScheme));
    CHECK_FALSE(client::isBrowserFileToken("/tmp/a.csv"));
    CHECK_FALSE(client::isBrowserFileToken("browser-file:"));
    REQUIRE(table.find(first) != nullptr);
    CHECK(table.find(first)->bytes == "1,2");
    CHECK(table.find(first) == table.find(first));  // the file is held, not copied out
    CHECK(table.find(second)->bytes == "3,4");
    CHECK(table.size() == 2);

    table.release(first);
    CHECK(table.find(first) == nullptr);
    CHECK(table.find(second) != nullptr);
    table.release(first);  // already gone: nothing changes
    CHECK(table.size() == 1);
    // A released token is not reissued to another file.
    std::string const third = table.add({.name = "c", .mediaType = {}, .bytes = {}});
    CHECK(third != first);
    CHECK(third != second);
    table.releaseAll();
    CHECK(table.size() == 0);
    CHECK(table.find(second) == nullptr);
}

// Mutation: release the entry once its read ended.
TEST_CASE("browser files: a read takes the bytes from the table, not from disk, and leaves the entry",
          "[client][browser-files]") {
    Fixture fixture;
    std::string const token =
        fixture.table->add({.name = "report.csv", .mediaType = "text/csv", .bytes = "a,b\n1,2\n"});
    auto const got = fixture.read(ui::Value{token});
    REQUIRE(got.has_value());
    CHECK(got->name == "report.csv");
    CHECK(got->mediaType == "text/csv");
    CHECK(got->bytes == "a,b\n1,2\n");
    // A preview reads the file, and the upload that follows reads it again.
    CHECK(fixture.table->find(token) != nullptr);
    REQUIRE(fixture.read(ui::Value{token}).has_value());

    fixture.table->release(token);
    auto const gone = fixture.read(ui::Value{token});
    REQUIRE_FALSE(gone.has_value());
    CHECK(gone.error() == "the picked file is no longer available");
}

TEST_CASE("browser files: a pick of several reads the first, and one over the cap is refused and kept",
          "[client][browser-files]") {
    Fixture fixture;
    std::string const first = fixture.table->add({.name = "one.bin", .mediaType = {}, .bytes = "12345"});
    std::string const second = fixture.table->add({.name = "two.bin", .mediaType = {}, .bytes = "6"});
    auto const got = fixture.read(ui::Value{ui::ValueList{ui::Value{first}, ui::Value{second}}});
    REQUIRE(got.has_value());
    CHECK(got->name == "one.bin");

    std::string const large =
        fixture.table->add({.name = "large.bin", .mediaType = {}, .bytes = std::string(32, 'x')});
    auto const refused = fixture.read(ui::Value{large}, 16);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error() == "large.bin is 32 bytes, over the 16-byte inline cap");
    CHECK(fixture.table->find(large) != nullptr);
}

TEST_CASE("browser files: without a table a token is a path like any other", "[client][browser-files]") {
    client::LocalSource source{probe::app(), client::LocalSetup{}};
    client::ApplicationHost host{source, &anyone, {}, [](client::SignedIn const&) {}, [] {}};
    std::optional<std::expected<ui::InlineFile, std::string>> result;
    CHECK(host.readFile(ui::Value{"browser-file:1"}, 1024,
                        [&result](std::expected<ui::InlineFile, std::string> got) { result = std::move(got); }));
    REQUIRE(result.has_value());
    CHECK_FALSE(result->has_value());
    CHECK(result->error().starts_with("cannot read"));
}

// Mutation: write into the downloads directory though a saver is set.
TEST_CASE("browser files: a save with a saver goes to the browser's save, and a preview still does not",
          "[client][browser-files]") {
    Fixture fixture;
    std::optional<std::expected<ui::Value, std::string>> result;
    CHECK(fixture.host.saveFile(ui::InlineFile{.name = "out.csv", .mediaType = "text/csv", .bytes = "x,y"}, "dialog",
                                [&result](std::expected<ui::Value, std::string> got) { result = std::move(got); }));
    REQUIRE(result.has_value());
    REQUIRE(result->has_value());
    REQUIRE(fixture.saved.size() == 1);
    CHECK(fixture.saved.front().name == "out.csv");
    CHECK(fixture.saved.front().mediaType == "text/csv");
    CHECK(fixture.saved.front().bytes == "x,y");
    CHECK_FALSE(
        std::filesystem::exists(std::filesystem::temp_directory_path() / "morph-browser-files-none" / "out.csv"));

    CHECK_FALSE(fixture.host.saveFile(ui::InlineFile{.name = "p.png", .mediaType = {}, .bytes = "x"}, "preview",
                                      [](std::expected<ui::Value, std::string>) {}));
    CHECK(fixture.saved.size() == 1);
}

TEST_CASE("browser files: signing out forgets every file the user picked", "[client][browser-files]") {
    Fixture fixture;
    std::string const token = fixture.table->add({.name = "a", .mediaType = {}, .bytes = "1"});
    fixture.host.signOut();
    CHECK(fixture.table->find(token) == nullptr);
}

namespace {

/// A host over an open local source, a table of browser files, and a saver; files the source holds are filed through
/// it.
struct Opened {
    FakeAppContext context;
    client::LocalSource source{probe::app(), client::LocalSetup{}};
    std::shared_ptr<client::BrowserFileTable> table = std::make_shared<client::BrowserFileTable>();
    std::vector<client::BrowserFile> saved;
    std::unique_ptr<client::ApplicationHost> host;

    Opened() {
        std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
        source.open(context,
                    [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
        REQUIRE(pumpUntil(context.owner(), [&opened] { return opened.has_value(); }));
        REQUIRE(opened->has_value());
        host = std::make_unique<client::ApplicationHost>(
            source, &anyone, std::filesystem::path{}, [](client::SignedIn const&) {}, [] {});
        host->setBrowserFiles(table);
        host->setBrowserSaver([this](client::BrowserFile const& file) { saved.push_back(file); });
    }
    ~Opened() { source.close(); }
    Opened(Opened const&) = delete;
    Opened& operator=(Opened const&) = delete;
    Opened(Opened&&) = delete;
    Opened& operator=(Opened&&) = delete;

    /// Runs `uploadFor` of @p token as the mutation of @p action, to the reference it answers or the failure.
    std::expected<ui::Value, std::string> upload(std::string const& token, std::string const& action) {
        std::optional<std::expected<ui::Value, std::string>> result;
        bool const taken =
            host->uploadFor(ui::UploadRequest{.file = ui::Value{token}, .modelType = "Probe_Model", .action = action},
                            {}, [&result](std::expected<ui::Value, std::string> done) { result = std::move(done); });
        REQUIRE(taken);
        REQUIRE(pumpUntil(context.owner(), [&result] { return result.has_value(); }));
        return *std::move(result);
    }
};

}  // namespace

// Mutation: release the entry when the upload ends.
TEST_CASE(
    "browser files: an upload sends the table's bytes, and a read and a second upload, which is what a retry is, find "
    "them again",
    "[client][browser-files]") {
    Opened opened;
    std::string const token = opened.table->add({.name = "scan.bin", .mediaType = "image/png", .bytes = "0123456789"});
    auto const ref = opened.upload(token, "Probe_Attach");
    REQUIRE(ref.has_value());
    CHECK(opened.table->find(token) != nullptr);
    // What the file store holds is what the table held.
    std::optional<std::expected<ui::DownloadedFile, std::string>> filed;
    opened.source.files()->download(
        *ref->asString(), {},
        [&filed](std::expected<ui::DownloadedFile, std::string> got) { filed = std::move(got); });
    REQUIRE(pumpUntil(opened.context.owner(), [&filed] { return filed.has_value(); }));
    REQUIRE(filed->has_value());
    CHECK((*filed)->bytes == "0123456789");
    CHECK((*filed)->name == "scan.bin");

    // A read after the upload, and a second upload, still find the file.
    std::optional<std::expected<ui::InlineFile, std::string>> read;
    CHECK(opened.host->readFile(ui::Value{token}, 1024,
                                [&read](std::expected<ui::InlineFile, std::string> got) { read = std::move(got); }));
    REQUIRE(read.has_value());
    CHECK(read->has_value());
    CHECK(opened.upload(token, "Probe_Attach").has_value());

    // An upload of a token the table lost fails, and never reads a path.
    opened.table->release(token);
    auto const lost = opened.upload(token, "Probe_Attach");
    REQUIRE_FALSE(lost.has_value());
    CHECK(lost.error() == "the picked file is no longer available");
}

TEST_CASE("browser files: a download with a saver goes to the browser under the suggested name",
          "[client][browser-files]") {
    Opened opened;
    std::string const token =
        opened.table->add({.name = "report.pdf", .mediaType = "application/pdf", .bytes = "%PDF"});
    auto const ref = opened.upload(token, "Probe_Attach");
    REQUIRE(ref.has_value());

    std::optional<std::expected<ui::Value, std::string>> saved;
    CHECK(opened.host->download(*ref, "dialog", ui::Value{"renamed.pdf"},
                                [&saved](std::expected<ui::Value, std::string> got) { saved = std::move(got); }));
    REQUIRE(pumpUntil(opened.context.owner(), [&saved] { return saved.has_value(); }));
    REQUIRE(saved->has_value());
    REQUIRE(opened.saved.size() == 1);
    CHECK(opened.saved.front().name == "renamed.pdf");
    CHECK(opened.saved.front().bytes == "%PDF");
    // Without a suggestion the file keeps the name it was filed under.
    saved.reset();
    CHECK(opened.host->download(*ref, "dialog", ui::Value{},
                                [&saved](std::expected<ui::Value, std::string> got) { saved = std::move(got); }));
    REQUIRE(pumpUntil(opened.context.owner(), [&saved] { return saved.has_value(); }));
    REQUIRE(opened.saved.size() == 2);
    CHECK(opened.saved.back().name == "report.pdf");
}

namespace {

/// A folder of its own under the temp directory, removed with the object.
struct ScratchFolder {
    std::filesystem::path path;
    explicit ScratchFolder(std::string_view name) : path{std::filesystem::temp_directory_path() / name} {
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
    }
    ~ScratchFolder() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
    ScratchFolder(ScratchFolder const&) = delete;
    ScratchFolder& operator=(ScratchFolder const&) = delete;
    ScratchFolder(ScratchFolder&&) = delete;
    ScratchFolder& operator=(ScratchFolder&&) = delete;
};

std::string utf8(std::u8string_view text) { return {text.begin(), text.end()}; }

/// What the file store holds for @p ref: its name and its bytes.
std::pair<std::string, std::string> filed(Opened& opened, ui::Value const& ref) {
    std::optional<std::expected<ui::DownloadedFile, std::string>> got;
    opened.source.files()->download(
        *ref.asString(), {}, [&got](std::expected<ui::DownloadedFile, std::string> file) { got = std::move(file); });
    REQUIRE(pumpUntil(opened.context.owner(), [&got] { return got.has_value(); }));
    REQUIRE(got->has_value());
    return {(*got)->name, (*got)->bytes};
}

}  // namespace

// Mutation: build the path from the `std::string` and read it back with `string()` (Windows: the file is not found,
// and the download lands under another name).
TEST_CASE("client files: an upload and a download keep a name that is not ASCII", "[client][files]") {
    ScratchFolder const folder{"morph-client-files-names"};
    std::filesystem::path const local = folder.path / std::u8string{u8"отчёт.csv"};
    {
        std::ofstream out{local, std::ios::binary};
        out << "a,b";
    }
    Opened opened;
    auto const ref = opened.upload(utf8(local.u8string()), "Probe_Attach");
    REQUIRE(ref.has_value());
    CHECK(filed(opened, *ref) == std::pair<std::string, std::string>{utf8(u8"отчёт.csv"), "a,b"});

    client::ApplicationHost saving{opened.source, &anyone, folder.path, [](client::SignedIn const&) {}, [] {}};
    std::optional<std::expected<ui::Value, std::string>> saved;
    CHECK(saving.download(*ref, "dialog", ui::Value{utf8(u8"übersicht.csv")},
                          [&saved](std::expected<ui::Value, std::string> got) { saved = std::move(got); }));
    REQUIRE(pumpUntil(opened.context.owner(), [&saved] { return saved.has_value(); }));
    REQUIRE(saved->has_value());
    std::filesystem::path const written = folder.path / std::u8string{u8"übersicht.csv"};
    CHECK(std::filesystem::exists(written));
    CHECK(*(*saved)->asString() == utf8(written.u8string()));
}

// Mutation: check only that the file opens (Linux: the folder uploads as an empty file).
TEST_CASE("client files: a folder is not uploaded as a file", "[client][files]") {
    ScratchFolder const folder{"morph-client-files-folder"};
    Opened opened;
    auto const refused = opened.upload(utf8(folder.path.u8string()), "Probe_Attach");
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error() == "cannot read " + utf8(folder.path.u8string()));
}

// Mutation: send the name as it is (the stored name keeps the stray byte, which the wire refuses).
TEST_CASE("client files: an upload whose name is not valid UTF-8 sends the name with the stray bytes replaced",
          "[client][files]") {
    Opened opened;
    std::string const token = opened.table->add({.name = "caf\xE9.csv", .mediaType = "text/csv", .bytes = "x"});
    auto const ref = opened.upload(token, "Probe_Attach");
    REQUIRE(ref.has_value());
    CHECK(filed(opened, *ref).first == "caf\xEF\xBF\xBD.csv");
}

#ifdef __linux__
namespace {

// Lets no file of this process grow past @p bytes, as a full disk does, while it stands.
class FileSizeLimit final {
public:
    explicit FileSizeLimit(rlim_t bytes) : _before{std::signal(SIGXFSZ, SIG_IGN)} {
        getrlimit(RLIMIT_FSIZE, &_limit);
        rlimit lowered = _limit;
        lowered.rlim_cur = bytes;
        setrlimit(RLIMIT_FSIZE, &lowered);
    }
    ~FileSizeLimit() {
        setrlimit(RLIMIT_FSIZE, &_limit);
        static_cast<void>(std::signal(SIGXFSZ, _before));
    }
    FileSizeLimit(FileSizeLimit const&) = delete;
    FileSizeLimit& operator=(FileSizeLimit const&) = delete;
    FileSizeLimit(FileSizeLimit&&) = delete;
    FileSizeLimit& operator=(FileSizeLimit&&) = delete;

private:
    rlimit _limit{};
    void (*_before)(int);
};

}  // namespace

// Mutations: check the stream before it is closed (the save to a full disk reports success); write under the
// download's own name (a cut file stays there and reads as the download).
TEST_CASE("client files: a download whose last bytes cannot be written fails and leaves nothing", "[client][files]") {
    Opened opened;
    ScratchFolder const folder{"morph-client-files-full"};
    std::string const token = opened.table->add({.name = "full", .mediaType = {}, .bytes = "abc"});
    auto const ref = opened.upload(token, "Probe_Attach");
    REQUIRE(ref.has_value());
    client::ApplicationHost saving{opened.source, &anyone, folder.path, [](client::SignedIn const&) {}, [] {}};
    std::optional<std::expected<ui::Value, std::string>> saved;
    {
        FileSizeLimit const full{1};
        CHECK(saving.download(*ref, "dialog", ui::Value{"full"},
                              [&saved](std::expected<ui::Value, std::string> got) { saved = std::move(got); }));
        static_cast<void>(pumpUntil(opened.context.owner(), [&saved] { return saved.has_value(); }));
    }
    REQUIRE(saved.has_value());
    REQUIRE_FALSE(saved->has_value());
    CHECK(saved->error() == "cannot write " + utf8((folder.path / "full").u8string()));
    CHECK(std::filesystem::is_empty(folder.path));
}
#endif

// Mutations: open the target itself (the earlier file is replaced); leave the partial file after a failed write.
TEST_CASE("a saved file takes a free name beside the one that is there, and a failed save leaves nothing",
          "[client][browser-files]") {
    auto const directory = std::filesystem::temp_directory_path() / "morph-saved-files";
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);
    client::LocalSource source{probe::app(), client::LocalSetup{}};
    auto const save = [&source](std::filesystem::path const& into, std::string bytes) {
        client::ApplicationHost host{source, &anyone, into, [](client::SignedIn const&) {}, [] {}};
        std::optional<std::expected<ui::Value, std::string>> result;
        CHECK(host.saveFile(ui::InlineFile{.name = "report.csv", .mediaType = "text/csv", .bytes = std::move(bytes)},
                            "dialog",
                            [&result](std::expected<ui::Value, std::string> got) { result = std::move(got); }));
        REQUIRE(result.has_value());
        return *std::move(result);
    };
    auto const read = [&directory](std::string const& name) {
        std::ifstream in{directory / name, std::ios::binary};
        return std::string{std::istreambuf_iterator<char>{in}, {}};
    };
    REQUIRE(save(directory, "first").has_value());
    auto const second = save(directory, "second");
    REQUIRE(second.has_value());
    REQUIRE(second->asString() != nullptr);
    CHECK(second->asString()->ends_with("report (1).csv"));
    REQUIRE(save(directory, "third").has_value());
    CHECK(read("report.csv") == "first");
    CHECK(read("report (1).csv") == "second");
    CHECK(read("report (2).csv") == "third");
    CHECK(std::distance(std::filesystem::directory_iterator{directory}, {}) == 3);
    std::filesystem::remove_all(directory);
    CHECK_FALSE(save(directory, "nowhere").has_value());
}
