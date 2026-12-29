// SPDX-License-Identifier: Apache-2.0
//
// Jobs whose result is a file: where its bytes go, how long they stay, and what a refused file does to the job. See
// `docs/spec/core/jobs.md`, "Results and files".

#include <algorithm>
#include <catch2/catch_template_test_macros.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <functional>
#include <iterator>
#include <memory>
#include <morph/core/action_refusal.hpp>
#include <morph/core/async.hpp>
#include <morph/core/bridge.hpp>
#include <morph/core/model.hpp>
#include <morph/core/remote.hpp>
#include <morph/jobs/job.hpp>
#include <morph/jobs/jobs.hpp>
#include <morph/jobs/jobs_config.hpp>
#include <morph/journal/action_log.hpp>
#include <morph/ui/file_store.hpp>
#include <morph/util/json_write.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "jobs_support.hpp"
#include "test_support.hpp"

using namespace jobs_test;
using morph::jobs::DismissJob;
using morph::jobs::File;
using morph::jobs::GetJob;
using morph::jobs::GetJobResult;
using morph::jobs::JobState;
using morph::jobs::Start;
using morph::jobs::Step;
using morph::ui::FileError;

// File-scope, not anonymous-namespaced: glaze's reflection of an action needs a type with linkage.
// NOLINTBEGIN(misc-use-internal-linkage)

/// Exports in one step; not repeatable.
struct FileExport {
    std::string name = "all.csv";
    std::string bytes;
};
/// Exports in `steps` steps; repeatable.
struct FileExportSteps {
    std::int64_t steps = 2;
    std::string bytes;
    std::optional<std::int64_t> resume;
};
/// Exports in a coroutine; throws when told.
struct FileExportTask {
    std::string bytes;
    bool fails = false;
};
struct FileModel {
    File execute(FileExport const& action);
    Step<File, std::int64_t> execute(FileExportSteps const& action);
    core::async::Task<File> execute(FileExportTask action);
};
// NOLINTEND(misc-use-internal-linkage)

template <>
struct morph::model::ModelFacts<FileModel> {
    static constexpr bool stateless = true;
};
BRIDGE_REGISTER_MODEL(FileModel, "File_Model")
BRIDGE_REGISTER_ACTION(FileModel, FileExport, "File_Export")
BRIDGE_REGISTER_ACTION(FileModel, FileExportSteps, "File_ExportSteps")
BRIDGE_REGISTER_ACTION(FileModel, FileExportTask, "File_ExportTask")
BRIDGE_REGISTER_JOB(FileModel, FileExport, (morph::jobs::JobOptions{.startable = true, .keepFor = 1h}))
BRIDGE_REGISTER_JOB(FileModel, FileExportSteps,
                    (morph::jobs::JobOptions{.startable = true, .repeat = morph::jobs::Repeat{}}))
BRIDGE_REGISTER_JOB(FileModel, FileExportTask, (morph::jobs::JobOptions{.startable = true}))

namespace {

/// The runs of every handler.
int& runs() {
    static int count = 0;
    return count;
}

/// A file store in memory that counts what is kept, and refuses or throws when told.
class Files final : public morph::ui::IFileStore {
public:
    std::expected<std::string, FileError> begin(std::string const& principal, morph::ui::FileInfo info) override {
        return _files.begin(principal, std::move(info));
    }
    std::expected<std::size_t, FileError> append(std::string const& principal, std::string const& upload,
                                                 std::size_t offset, std::string_view bytes) override {
        return _files.append(principal, upload, offset, bytes);
    }
    std::expected<std::string, FileError> finish(std::string const& principal, std::string const& upload) override {
        return _files.finish(principal, upload);
    }
    std::expected<std::string, FileError> issue(std::string const& principal, morph::ui::FileInfo info,
                                                std::string bytes) override {
        return _files.issue(principal, std::move(info), std::move(bytes));
    }
    std::expected<morph::ui::FileSlice, FileError> read(std::string const& principal, std::string const& ref,
                                                        std::size_t offset, std::size_t length) override {
        return _files.read(principal, ref, offset, length);
    }
    void releasePrincipal(std::string const& principal) override { _files.releasePrincipal(principal); }
    [[nodiscard]] bool keepsFiles() const noexcept override { return keeping; }
    std::expected<std::string, FileError> keep(std::string const& principal, std::string const& key,
                                               morph::ui::FileInfo info, std::string bytes) override {
        if (onKeep) {
            onKeep();
        }
        auto ref = _files.keep(principal, key, std::move(info), std::move(bytes));
        if (ref) {
            refs.push_back(*ref);
        }
        return ref;
    }
    void discardKept(std::string const& principal, std::string const& key) override {
        dropped.push_back(key);
        if (key == stuck) {
            throw std::runtime_error{"the disk is gone"};
        }
        _files.discardKept(principal, key);
    }
    /// How many of the files ever kept for @p principal are still there.
    [[nodiscard]] std::ptrdiff_t left(std::string const& principal) {
        return std::ranges::count_if(
            refs, [&](std::string const& ref) { return _files.read(principal, ref, 0, 1).has_value(); });
    }

    // NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes): the tests set and read them.
    bool keeping = true;
    std::function<void()> onKeep;
    std::vector<std::string> refs;
    std::vector<std::string> dropped;
    /// The key whose file cannot be dropped.
    std::string stuck;
    // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes)

private:
    morph::ui::MemoryFileStore _files{{.maxFileBytes = 1000}};
};

struct Rig : Rows {
    Rig() { runs() = 0; }
    [[nodiscard]] std::function<void(JobsConfig&, morph::backend::ServerConfig&)> config() const {
        return [store = files](JobsConfig& jobs, auto&) { jobs.files = store; };
    }
    std::shared_ptr<Files> files = std::make_shared<Files>();
};

/// What @p action is refused with when it is called on the backend itself, outside a job.
template <typename Action>
std::string codeOutside(Process<Local>& process, Action action) {
    std::string code;
    morph::bridge::BridgeHandler<FileModel> model{*process.bridge, &process.pool};
    model.execute(std::move(action))
        .then([&](auto const&) { code = "ran"; })
        .onError([&](std::exception_ptr const& error) {
            try {
                std::rethrow_exception(error);
            } catch (morph::model::ActionRefusal const& refusal) {
                code = refusal.code();
            } catch (std::exception const& other) {
                code = other.what();
            }
        });
    process.pool.runAll();
    return code;
}

}  // namespace

File FileModel::execute(FileExport const& action) {
    ++runs();
    return {.name = action.name, .type = "text/csv", .bytes = action.bytes};
}

Step<File, std::int64_t> FileModel::execute(FileExportSteps const& action) {
    ++runs();
    auto const done = action.resume.value_or(0) + 1;
    if (done < action.steps) {
        return {.next = done};
    }
    return {.result = File{.name = "steps.csv", .type = "text/csv", .bytes = action.bytes}};
}

core::async::Task<File> FileModel::execute(FileExportTask action) {
    ++runs();
    if (action.fails) {
        throw std::runtime_error{"the export broke"};
    }
    co_return File{.name = "task.csv", .type = "text/csv", .bytes = std::move(action.bytes)};
}

TEMPLATE_TEST_CASE("jobs files: a job's file is its principal's to read, and no JSON holds it", "[jobs][files]", Local,
                   Remote) {
    Rig rig;
    Process<TestType> process{rig, rig.config()};
    Client<TestType> ada{process, "ada"};
    std::string const secret{"id;result\n1;4.2\n"};
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a mix-up fails the first check.
    auto const check = [&](std::string const& jobId, std::string const& name, std::string const& bytes) {
        process.run();
        auto const row = rig.row(jobId);
        REQUIRE(row.state == JobState::Succeeded);
        REQUIRE(row.file);
        CHECK(row.file->name == name);
        CHECK(row.file->type == "text/csv");
        CHECK(row.file->size == std::ssize(bytes));
        CHECK(row.result.contains(R"("size":)" + std::to_string(bytes.size())));
        CHECK_FALSE(row.result.contains("bytes"));

        auto const view = ada.call(GetJob{jobId});
        REQUIRE(view);
        REQUIRE(view->file);
        auto const slice = rig.files->read("ada", view->file->ref, 0, 1000);
        REQUIRE(slice);
        CHECK(slice->bytes == bytes);
        CHECK(slice->info.name == name);
        CHECK(slice->info.type == "text/csv");
        CHECK_FALSE(rig.files->read("bob", view->file->ref, 0, 1000));
        auto const result = ada.call(GetJobResult{jobId});
        REQUIRE(result);
        CHECK(morph::jobs::resultOf<FileExport>(*result).size == std::ssize(bytes));
        CHECK(morph::jobs::resultOf<FileExport>(*result).name == name);
    };
    auto const oneStep = ada.call(Start{FileExport{.name = "one.csv", .bytes = secret}});
    REQUIRE(oneStep);
    check(oneStep->id, "one.csv", secret);
    // The files of a job outlast its principal's sessions.
    rig.files->releasePrincipal("ada");
    CHECK(rig.files->left("ada") == 1);

    auto const stepped = ada.call(Start{FileExportSteps{.steps = 3, .bytes = secret}});
    REQUIRE(stepped);
    check(stepped->id, "steps.csv", secret);
    CHECK(rig.files->refs.size() == 2);
    auto const task = ada.call(Start{FileExportTask{.bytes = secret}});
    REQUIRE(task);
    check(task->id, "task.csv", secret);
    auto const nothing = ada.call(Start{FileExport{.name = "empty.csv", .bytes = ""}});
    REQUIRE(nothing);
    check(nothing->id, "empty.csv", "");
}

TEST_CASE("jobs files: an operator sees a file's name and no reference", "[jobs][files]") {
    Rig rig;
    Process<Remote> process{rig, rig.config()};
    process.authorizer->operators = {"olga:File_Model/File_Export"};
    auto const jobId = rig.queue<FileModel>(FileExport{.bytes = "x"});
    process.run();
    Client<Remote> olga{process, "olga"};
    auto const view = olga.call(GetJob{jobId});
    REQUIRE(view);
    REQUIRE(view->file);
    CHECK(view->file->name == "all.csv");
    CHECK(view->file->ref.empty());
}

TEST_CASE("jobs files: the journal has a file's name and not its bytes", "[jobs][files]") {
    Rig rig;
    morph::testing::InlineExecutor inlined;
    auto log = std::make_shared<morph::journal::InMemoryActionLog>(inlined);
    Process<Remote> process{rig, [&](JobsConfig& jobs, morph::backend::ServerConfig& config) {
                                jobs.files = rig.files;
                                config.logProvider = [log](std::string_view, std::string_view)
                                    -> std::shared_ptr<morph::journal::IActionLog> { return log; };
                            }};
    rig.queue<FileModel>(FileExport{.bytes = "xyz"});
    process.run();
    auto const entries = log->entries();
    REQUIRE(entries.size() == 1);
    CHECK(entries.front().result.contains("all.csv"));
    CHECK(entries.front().result.contains(R"("size":3)"));
    CHECK_FALSE(entries.front().result.contains("xyz"));
}

TEST_CASE("jobs files: an action that returns a file runs only as a job", "[jobs][files]") {
    Rig rig;
    Process<Local> process{rig, rig.config()};
    CHECK(codeOutside(process, FileExport{.bytes = "x"}) == "morph.jobs.onlyAsJob");
    CHECK(codeOutside(process, FileExportSteps{.bytes = "x"}) == "morph.jobs.onlyAsJob");
    CHECK(codeOutside(process, FileExportTask{.bytes = "x"}) == "morph.jobs.onlyAsJob");
    CHECK(runs() == 0);

    auto& dispatcher = morph::model::detail::defaultDispatcher();
    morph::model::detail::ModelHolder<FileModel> holder;
    CHECK_THROWS_AS(dispatcher.dispatch("File_Model", "File_Export", holder, "{}"), morph::model::ActionRefusal);
    CHECK(runs() == 0);
    // Replay runs what a job once ran, and keeps no file.
    holder.markReconstructing(true);
    CHECK(dispatcher.dispatch("File_Model", "File_Export", holder, R"({"bytes":"xy"})").contains(R"("size":2)"));
    CHECK_FALSE(holder.takeFile());
}

TEMPLATE_TEST_CASE("jobs files: a job whose file is refused fails and is not tried again", "[jobs][files]", Local,
                   Remote) {
    Rig rig;
    Process<TestType> process{rig, rig.config()};
    std::string reason;
    std::string bytes{"x"};
    SECTION("too large") {
        reason = "too large";
        bytes.assign(1001, 'x');
    }
    SECTION("a store that throws") {
        reason = "unavailable";
        rig.files->onKeep = [] { throw std::runtime_error{"the password is hunter2"}; };
    }
    auto const once = rig.queue<FileModel>(FileExport{.bytes = bytes});
    auto const repeatable = rig.queue<FileModel>(FileExportSteps{.steps = 1, .bytes = bytes});
    process.run();
    rig.pass(50min);
    process.run();
    CHECK(runs() == 2);
    for (auto const& jobId : {once, repeatable}) {
        auto const row = rig.row(jobId);
        CHECK(row.state == JobState::Failed);
        CHECK_FALSE(row.file);
        CHECK(row.result.empty());
        REQUIRE(row.error);
        CHECK(row.error->code == "morph.jobs.file");
        REQUIRE(row.error->args.size() == 1);
        CHECK(row.error->args.front().name == "reason");
        CHECK(row.error->args.front().value == reason);
        CHECK_FALSE(row.error->message.contains("hunter2"));
    }
    // The step itself took effect.
    CHECK(rig.row(once).mayHaveRun);
    CHECK_FALSE(rig.row(repeatable).mayHaveRun);
}

TEMPLATE_TEST_CASE("jobs files: a coroutine that throws instead of a file fails its job and keeps none",
                   "[jobs][files]", Local, Remote) {
    Rig rig;
    Process<TestType> process{rig, rig.config()};
    auto const jobId = rig.queue<FileModel>(FileExportTask{.bytes = "x", .fails = true});
    process.run();
    auto const row = rig.row(jobId);
    CHECK(row.state == JobState::Failed);
    REQUIRE(row.error);
    CHECK(row.error->message.contains("the export broke") != TestType::remote);
    CHECK_FALSE(row.file);
    CHECK(rig.files->refs.empty());
}

TEST_CASE("jobs files: a file of the largest size is kept", "[jobs][files]") {
    Rig rig;
    Process<Local> process{rig, rig.config()};
    auto const jobId = rig.queue<FileModel>(FileExport{.bytes = std::string(1000, 'x')});
    process.run();
    CHECK(rig.row(jobId).state == JobState::Succeeded);
}

TEMPLATE_TEST_CASE("jobs files: a last step that ran twice leaves one file", "[jobs][files]", Local, Remote) {
    Rig rig;
    auto const jobId = rig.queue<FileModel>(FileExportSteps{.steps = 1, .bytes = "x"});
    auto const once = rig.queue<FileModel>(FileExport{.bytes = "x"});
    {
        // The process ends when both files are kept and neither job is saved.
        Process<TestType> process{rig, rig.config()};
        process.store->before = [&](std::string_view call, JobRecord const* row) {
            if (call == "save" && row->file) {
                throw std::runtime_error{"the process is ending"};
            }
        };
        process.runTo([&] { return rig.files->refs.size() == 2; });
        process.crash();
    }
    CHECK(rig.files->left("ada") == 2);
    Process<TestType> process{rig, rig.config()};
    process.run();
    CHECK(rig.files->refs.size() == 3);
    CHECK(rig.files->left("ada") == 2);
    auto const row = rig.row(jobId);
    REQUIRE(row.file);
    CHECK(row.file->ref == rig.files->refs.back());

    // The other may not be repeated; its row does not know of the file, which goes with it all the same.
    REQUIRE(rig.row(once).state == JobState::Failed);
    REQUIRE_FALSE(rig.row(once).file);
    Client<TestType> ada{process, "ada"};
    CHECK(ada.call(DismissJob{once}));
    CHECK(rig.files->left("ada") == 1);
}

TEMPLATE_TEST_CASE("jobs files: a file goes with its job", "[jobs][files]", Local, Remote) {
    Rig rig;
    Process<TestType> process{rig, [&](JobsConfig& jobs, auto&) {
                                  jobs.files = rig.files;
                                  jobs.maxKeptPerPrincipal = 2;
                              }};
    auto const first = rig.queue<FileModel>(FileExport{.bytes = "x"});
    auto const second = rig.queue<FileModel>(FileExport{.bytes = "x"});
    process.run();
    REQUIRE(rig.files->left("ada") == 2);
    SECTION("dismissed") {
        Client<TestType> ada{process, "ada"};
        REQUIRE(ada.call(DismissJob{first}));
        CHECK(rig.files->left("ada") == 1);
        CHECK(rig.files->dropped == std::vector<std::string>{first});
        // One whose file cannot be dropped stays, and its owner is told that this failed.
        rig.files->stuck = second;
        CHECK_FALSE(ada.call(DismissJob{second}));
        CHECK_FALSE(ada.code.empty());
        CHECK(rig.rows->find(second));
    }
    SECTION("one too many") {
        rig.queue<FileModel>(FileExport{.bytes = "x"});
        process.run();
        CHECK_FALSE(rig.rows->find(first));
        CHECK(rig.files->left("ada") == 2);
    }
    SECTION("expired") {
        rig.files->stuck = first;
        rig.pass(1h);
        process.run();
        // One whose file cannot be dropped stops no other, and is asked for again.
        CHECK(rig.rows->find(first));
        CHECK_FALSE(rig.rows->find(second));
        CHECK(rig.files->left("ada") == 1);
        rig.files->stuck.clear();
        process.run();
        CHECK_FALSE(rig.rows->find(first));
        CHECK(rig.files->left("ada") == 0);
    }
}

TEST_CASE("jobs files: a job without a file asks the file store for nothing", "[jobs][files]") {
    Rig rig;
    Process<Local> process{rig, rig.config()};
    auto const jobId = rig.queue<FileModel>(FileExport{.bytes = "x"});
    process.run();
    // An action this build does not know, whose row has a file.
    auto row = rig.row(jobId);
    row.actionType = "File_Gone";
    rig.rows->save(row);
    auto other = row;
    other.id = "job:other";
    other.file.reset();
    rig.rows->insert(other);
    Client<Local> ada{process, "ada"};
    CHECK(ada.call(DismissJob{"job:other"}));
    CHECK(rig.files->dropped.empty());
    CHECK(ada.call(DismissJob{jobId}));
    CHECK(rig.files->dropped == std::vector<std::string>{jobId});
}

TEST_CASE("jobs files: a backend whose jobs return files needs a store that keeps them", "[jobs][files]") {
    auto const files = std::make_shared<Files>();
    JobsConfig config{.store = std::make_shared<MemoryJobStore>(), .files = files};
    CHECK_NOTHROW(config.validate());
    files->keeping = false;
    CHECK_THROWS_AS(config.validate(), std::invalid_argument);
    config.files = nullptr;
    CHECK_THROWS_AS(config.validate(), std::invalid_argument);
}
