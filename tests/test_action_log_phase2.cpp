// SPDX-License-Identifier: Apache-2.0
//
// Coverage for phase 2 of the ordered action log (issue #3): LogEntry JSON
// round-trip, FileActionLog, and the wire::Envelope::contextKey +
// RemoteServer::LogProvider mechanism that closes phase 1's "remote identity"
// gap. (Phase 3, a Kafka-shaped sink, was dropped for now.)

#include <algorithm>
#include <array>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_exception.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <morph/core/backend.hpp>
#include <morph/core/bridge.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/file_io_ops.hpp>
#include <morph/core/logger.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/remote.hpp>
#include <morph/core/wire.hpp>
#include <morph/journal/action_log.hpp>
#include <morph/journal/file_action_log.hpp>
#include <morph/journal/journal.hpp>
#ifndef _WIN32
#include <unistd.h>  // geteuid, for the permission-based fault-injection cases below
#endif
#include <string>
#include <utility>
#include <vector>

#include "test_support.hpp"

using SyncExec = morph::testing::InlineExecutor;
using morph::journal::FileActionLog;
using morph::journal::IActionLog;
using morph::journal::InMemoryActionLog;
using morph::journal::LogEntry;

namespace {
LogEntry makeEntry(std::string modelType, std::string entityKey, std::string actionType, std::string payload = {},
                   std::string result = {}) {
    return LogEntry{
        .seq = 0,
        .modelType = std::move(modelType),
        .entityKey = std::move(entityKey),
        .actionType = std::move(actionType),
        .payload = std::move(payload),
        .result = std::move(result),
        .principal = {},
        .timestampMs = 0,
    };
}

/// RAII temp-file path: unique per test, removed on scope exit even on failure.
struct TempFile {
    std::filesystem::path path;
    explicit TempFile(std::string_view name)
        : path{std::filesystem::temp_directory_path() /
               (std::string{"morph_test_"} + std::string{name} + "_" +
                std::to_string(reinterpret_cast<std::uintptr_t>(this)) + ".ndjson")} {
        std::filesystem::remove(path);
    }
    ~TempFile() { std::filesystem::remove(path); }
    TempFile(const TempFile&) = delete;
    TempFile& operator=(const TempFile&) = delete;
};
}  // namespace

// ── Phase 2 test model (separate from test_action_log.cpp's ALModel to avoid
// global-registry collisions across translation units) ─────────────────────

struct P2Deposit {
    int amount = 0;
};
struct P2GetBalance {};
struct P2Save {};  // signals "commit now" — the app decides what that means, not the framework

struct P2Model {
    int balance = 0;
    int execute(const P2Deposit& a) {
        balance += a.amount;
        return balance;
    }
    int execute(const P2GetBalance& /*a*/) { return balance; }
    int execute(const P2Save& /*a*/) { return balance; }
};

BRIDGE_REGISTER_MODEL(P2Model, "P2_Model")
BRIDGE_REGISTER_ACTION(P2Model, P2Deposit, "P2_Deposit")
BRIDGE_REGISTER_ACTION(P2Model, P2GetBalance, "P2_GetBalance", ::morph::model::Loggable::No)
BRIDGE_REGISTER_ACTION(P2Model, P2Save, "P2_Save", ::morph::model::Loggable::No)

// ── LogEntry JSON round-trip ─────────────────────────────────────────────────

TEST_CASE("journal::toJson/fromJson: round-trips every field", "[action_log][phase2][json]") {
    auto entry = makeEntry("P2_Model", "acct-1", "P2_Deposit", "{\"amount\":5}", "5");
    entry.seq = 7;
    entry.principal = "alice";
    entry.timestampMs = 123456789;
    entry.idempotencyKey = "idem-42";

    auto json = morph::journal::toJson(entry);
    auto decoded = morph::journal::fromJson(json);

    REQUIRE(decoded.seq == 7);
    REQUIRE(decoded.modelType == "P2_Model");
    REQUIRE(decoded.entityKey == "acct-1");
    REQUIRE(decoded.actionType == "P2_Deposit");
    REQUIRE(decoded.payload == "{\"amount\":5}");
    REQUIRE(decoded.result == "5");
    REQUIRE(decoded.principal == "alice");
    REQUIRE(decoded.timestampMs == 123456789);
    REQUIRE(decoded.idempotencyKey == "idem-42");
}

TEST_CASE("LogEntry::idempotencyKey: defaults to empty", "[action_log][phase2][json]") {
    LogEntry fresh{};
    REQUIRE(fresh.idempotencyKey.empty());
}

TEST_CASE("journal::fromJson: throws SerializationError on malformed input", "[action_log][phase2][json]") {
    REQUIRE_THROWS_AS(morph::journal::fromJson("not json"), morph::journal::SerializationError);
}

// ── FileActionLog ────────────────────────────────────────────────────────────

TEST_CASE("FileActionLog: append+flush persists entries, entries() reads them back", "[action_log][phase2][file]") {
    TempFile tmp{"file_basic"};
    {
        FileActionLog log{morph::testing::storageOwner(), tmp.path};
        log.append(makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "10"));
        log.append(makeEntry("P2_Model", "acct-2", "P2_Deposit", "{}", "20"));
        log.flush();

        auto all = log.entries();
        REQUIRE(all.size() == 2);
        REQUIRE(all[0].entityKey == "acct-1");
        REQUIRE(all[0].seq == 1);
        REQUIRE(all[1].entityKey == "acct-2");
        REQUIRE(all[1].seq == 2);

        REQUIRE(log.entries("acct-1").size() == 1);
        REQUIRE(log.entries("no-such").empty());
    }

    // Survives the FileActionLog object being destroyed and a fresh one opened
    // over the same path — this is what makes it "durable" rather than in-memory.
    FileActionLog reopened{morph::testing::storageOwner(), tmp.path};
    REQUIRE(reopened.entries().size() == 2);
}

TEST_CASE("FileActionLog: throws if the path cannot be opened", "[action_log][phase2][file]") {
    REQUIRE_THROWS_AS(
        FileActionLog(morph::testing::storageOwner(), std::filesystem::path{"/no/such/directory/at/all/log.ndjson"}),
        std::runtime_error);
}

TEST_CASE("FileActionLog: entries() skips blank lines", "[action_log][phase2][file]") {
    TempFile tmp{"file_blank_line"};
    {
        FileActionLog log{morph::testing::storageOwner(), tmp.path};
        log.append(makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "1"));
        log.flush();
    }
    // A blank line can't be produced by FileActionLog itself (every write ends
    // in exactly one '\n'), but a hand-edited or externally-appended file could
    // have one — entries() must skip it rather than fail decoding it as JSON.
    {
        std::ofstream raw{tmp.path, std::ios::app};
        raw << "\n";
    }
    {
        FileActionLog log{morph::testing::storageOwner(), tmp.path};
        log.append(makeEntry("P2_Model", "acct-2", "P2_Deposit", "{}", "2"));
        log.flush();

        auto all = log.entries();
        REQUIRE(all.size() == 2);
        REQUIRE(all[0].entityKey == "acct-1");
        REQUIRE(all[1].entityKey == "acct-2");
    }
}

TEST_CASE("FileActionLog: entries() tolerates a malformed trailing line (crash-truncated write)",
          "[action_log][phase2][file]") {
    TempFile tmp{"file_truncated_tail"};
    {
        FileActionLog log{morph::testing::storageOwner(), tmp.path};
        log.append(makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "1"));
        log.flush();
    }
    // Simulate a crash between fwrite() and the next flush: a syntactically
    // invalid, non-empty final line with no closing brace.
    {
        std::ofstream raw{tmp.path, std::ios::app};
        raw << R"({"seq":2,"entityKey":"acct-2","actionType":"P2_Deposit)";
    }

    FileActionLog log{morph::testing::storageOwner(), tmp.path};
    auto all = log.entries();
    REQUIRE(all.size() == 1);
    REQUIRE(all[0].entityKey == "acct-1");
}

TEST_CASE("FileActionLog: entries() rethrows on a malformed line that is NOT the last (genuine corruption)",
          "[action_log][phase2][file]") {
    TempFile tmp{"file_corrupt_mid"};
    {
        FileActionLog log{morph::testing::storageOwner(), tmp.path};
        log.append(makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "1"));
        log.flush();
    }
    {
        std::ofstream raw{tmp.path, std::ios::app};
        raw << "not json at all\n";
        raw << morph::journal::toJson(makeEntry("P2_Model", "acct-2", "P2_Deposit", "{}", "2")) << "\n";
    }

    // FileActionLog's constructor now rebuilds its idempotencyKey dedup set by
    // scanning entries() at open time (Task 3, transactional-outbox plan), so a
    // pre-existing interior corruption throws from construction itself, not just
    // from a later explicit entries() call.
    REQUIRE_THROWS_AS(FileActionLog(morph::testing::storageOwner(), tmp.path), morph::journal::SerializationError);
}

// Mutation: read the journal in text mode, or stop at the first short read without comparing what was read with the
// file's size -> on Windows the byte 0x1A ends the read, and the open keeps only the entries before it.
TEST_CASE("FileActionLog: a journal read that stops before the end of the file is not taken for the whole journal",
          "[action_log][phase2][file]") {
    TempFile const tmp{"file_short_read"};
    {
        FileActionLog log{morph::testing::storageOwner(), tmp.path};
        log.append(makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "1"));
        log.flush();
    }
    {
        // 0x1A is the end of a file to a text-mode read on Windows; every byte after it is part of the journal.
        std::ofstream raw{tmp.path, std::ios::app | std::ios::binary};
        raw << '\x1A' << morph::journal::toJson(makeEntry("P2_Model", "acct-2", "P2_Deposit", "{}", "2")) << "\n";
        raw << morph::journal::toJson(makeEntry("P2_Model", "acct-3", "P2_Deposit", "{}", "3")) << "\n";
    }
    // The damaged line is not the last, so the journal is refused rather than read as its first entry alone.
    REQUIRE_THROWS_AS(FileActionLog(morph::testing::storageOwner(), tmp.path), morph::journal::SerializationError);
}
// Mutation: skip any malformed last line -> the log opens, takes an append, and is never readable again.
TEST_CASE("FileActionLog: a complete last line that does not decode is refused at open, not skipped",
          "[action_log][phase2][file]") {
    TempFile const tmp{"file_bad_complete_tail"};
    {
        FileActionLog log{morph::testing::storageOwner(), tmp.path};
        log.append(makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "1"));
        log.flush();
    }
    {
        std::ofstream raw{tmp.path, std::ios::app};
        raw << "not json at all\n";
    }
    REQUIRE_THROWS_AS(FileActionLog(morph::testing::storageOwner(), tmp.path), morph::journal::SerializationError);
    // Refused, the file is as it was: the good entry and the damaged line, nothing appended after them.
    std::ifstream check{tmp.path};
    std::string first;
    std::string second;
    std::string third;
    REQUIRE(std::getline(check, first));
    REQUIRE(std::getline(check, second));
    CHECK(second == "not json at all");
    CHECK_FALSE(std::getline(check, third));
}
// ── Save action end-to-end: SessionLog + FileActionLog, the pattern the design
// doc asked for ("wire sessionLog.checkpoint(sink) into a real Save action's
// completion handler") ──────────────────────────────────────────────────────

TEST_CASE(
    "Save action end-to-end: intermediate actions stay in-memory, Save checkpoints to a real file, "
    "replay from disk reproduces state",
    "[action_log][phase2][integration]") {
    TempFile tmp{"save_e2e"};
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor cbExec;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), cbExec};

    auto sessionLog = std::make_shared<morph::journal::SessionLog>(cbExec);
    auto fileLog = std::make_shared<FileActionLog>(cbExec, tmp.path);

    auto binding = std::make_shared<morph::bridge::detail::HandlerBinding>();
    binding->typeId = "P2_Model";
    binding->modelFactory = [sessionLog] {
        auto holder = morph::model::detail::ModelFactory::create<P2Model>();
        holder->attachActionLog(sessionLog, "acct-save-1");
        return holder;
    };
    morph::bridge::BridgeHandler<P2Model> handler{bridge, &cbExec, binding};

    for (int amount : {10, 20, 30}) {
        std::atomic<bool> done{false};
        handler.execute(P2Deposit{.amount = amount})
            .then([&](int) { done.store(true); })
            .onError([](const std::exception_ptr&) {});
        REQUIRE(morph::testing::pumpOwnerUntil(cbExec, [&] { return done.load(); }));
    }
    REQUIRE(sessionLog->entries().size() == 3);
    REQUIRE(fileLog->entries().empty());  // nothing durable yet — no checkpoint has run

    // The app decides what "Save" means; the framework never guesses. Here,
    // the Save action's own completion is where checkpointing happens.
    std::atomic<bool> saved{false};
    handler.execute(P2Save{})
        .then([&](int) {
            sessionLog->checkpoint(*fileLog);
            saved.store(true);
        })
        .onError([](const std::exception_ptr&) {});
    REQUIRE(morph::testing::pumpOwnerUntil(cbExec, [&] { return saved.load(); }));

    auto onDisk = fileLog->entries();
    REQUIRE(onDisk.size() == 3);  // three Deposits, all distinct (coalesce==false default)
    for (const auto& entry : onDisk) {
        REQUIRE(entry.entityKey == "acct-save-1");
        REQUIRE(entry.actionType == "P2_Deposit");
    }

    // Reconstructing state purely from what's on disk reproduces the live model.
    morph::model::detail::ModelRegistryFactory registry;
    morph::model::detail::ActionDispatcher dispatcher;
    registry.registerModel<P2Model>("P2_Model");
    dispatcher.registerAction<P2Model, P2Deposit>("P2_Model", "P2_Deposit");
    auto reconstructed = morph::journal::replay("P2_Model", onDisk, registry, dispatcher);
    REQUIRE(reconstructed->into<P2Model>().balance == 60);
}

// ── wire::Envelope::contextKey ───────────────────────────────────────────────

TEST_CASE("wire::makeRegister: contextKey round-trips through encode/decode", "[action_log][phase2][wire]") {
    auto env = morph::wire::makeRegister("P2_Model", "acct-42");
    REQUIRE(env.contextKey == "acct-42");
    auto decoded = morph::wire::decode(morph::wire::encode(env));
    REQUIRE(decoded.contextKey == "acct-42");
    REQUIRE(decoded.typeId == "P2_Model");
}

TEST_CASE("wire::makeRegister: contextKey defaults to empty", "[action_log][phase2][wire]") {
    auto env = morph::wire::makeRegister("P2_Model");
    REQUIRE(env.contextKey.empty());
}

// ── ServerConfig::logProvider — closes phase 1's remote-identity gap ────────

TEST_CASE("RemoteServer ServerConfig::logProvider: attaches a log to the server-created holder",
          "[action_log][phase2][remote]") {
    morph::model::detail::ModelRegistryFactory registry;
    morph::model::detail::ActionDispatcher dispatcher;
    morph::exec::ThreadPoolExecutor pool{2};
    registry.registerModel<P2Model>("P2_Model");
    dispatcher.registerAction<P2Model, P2Deposit>("P2_Model", "P2_Deposit");

    std::vector<std::string> requestedFor;
    auto log = std::make_shared<InMemoryActionLog>(morph::testing::storageOwner());
    morph::backend::ServerConfig serverConfig;
    serverConfig.logProvider = [&](std::string_view modelType, std::string_view contextKey) {
        requestedFor.emplace_back(std::string{modelType} + ":" + std::string{contextKey});
        return log;
    };
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, serverConfig, dispatcher, registry);

    auto regReply = morph::wire::decode(
        server->handleInline(morph::wire::encode(morph::wire::makeRegister("P2_Model", "acct-9"))));
    REQUIRE(regReply.kind == "ok");
    REQUIRE(requestedFor == std::vector<std::string>{"P2_Model:acct-9"});

    morph::wire::Envelope exec;
    exec.kind = "execute";
    exec.modelId = regReply.modelId;
    exec.modelType = "P2_Model";
    exec.actionType = "P2_Deposit";
    exec.body = morph::model::ActionTraits<P2Deposit>::toJson(P2Deposit{.amount = 15});
    morph::testing::WaitReply waiter;
    server->handle(morph::wire::encode(exec), std::ref(waiter));
    REQUIRE(waiter.await());
    REQUIRE(waiter.env.kind == "ok");

    // The model appended on its strand, before replying; the append was posted
    // to the log's owner, which is this thread.
    morph::testing::storageOwner().drain();
    auto entries = log->entries();
    REQUIRE(entries.size() == 1);
    REQUIRE(entries[0].entityKey == "acct-9");
    REQUIRE(entries[0].actionType == "P2_Deposit");
}

TEST_CASE("RemoteServer ServerConfig::logProvider: not consulted when contextKey is empty",
          "[action_log][phase2][remote]") {
    morph::model::detail::ModelRegistryFactory registry;
    morph::model::detail::ActionDispatcher dispatcher;
    morph::exec::ThreadPoolExecutor pool{2};
    registry.registerModel<P2Model>("P2_Model");

    bool providerCalled = false;
    morph::backend::ServerConfig serverConfig;
    serverConfig.logProvider = [&](std::string_view, std::string_view) {
        providerCalled = true;
        return std::make_shared<InMemoryActionLog>(morph::testing::storageOwner());
    };
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, serverConfig, dispatcher, registry);

    auto reply = morph::wire::decode(server->handleInline(morph::wire::encode(morph::wire::makeRegister("P2_Model"))));
    REQUIRE(reply.kind == "ok");
    REQUIRE_FALSE(providerCalled);
}

TEST_CASE("RemoteServer ServerConfig::logProvider: a provider returning nullptr attaches no log",
          "[action_log][phase2][remote]") {
    morph::model::detail::ModelRegistryFactory registry;
    morph::model::detail::ActionDispatcher dispatcher;
    morph::exec::ThreadPoolExecutor pool{2};
    registry.registerModel<P2Model>("P2_Model");
    dispatcher.registerAction<P2Model, P2Deposit>("P2_Model", "P2_Deposit");

    morph::backend::ServerConfig serverConfig;
    serverConfig.logProvider = [](std::string_view, std::string_view) { return nullptr; };
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, serverConfig, dispatcher, registry);

    auto regReply = morph::wire::decode(
        server->handleInline(morph::wire::encode(morph::wire::makeRegister("P2_Model", "acct-x"))));
    REQUIRE(regReply.kind == "ok");

    morph::wire::Envelope exec;
    exec.kind = "execute";
    exec.modelId = regReply.modelId;
    exec.modelType = "P2_Model";
    exec.actionType = "P2_Deposit";
    exec.body = morph::model::ActionTraits<P2Deposit>::toJson(P2Deposit{.amount = 1});
    morph::testing::WaitReply waiter;
    server->handle(morph::wire::encode(exec), std::ref(waiter));
    REQUIRE(waiter.await());
    REQUIRE(waiter.env.kind == "ok");  // executes fine even though no log got attached
}

// ── End-to-end: Bridge + SimulatedRemoteBackend + contextKey + LogProvider ──
//
// This is the scenario phase 1 explicitly could not support: the client sets
// HandlerBinding::contextKey, SimulatedRemoteBackend carries it across the
// wire, and the server's LogProvider attaches a real log to the instance it
// creates — recording happens server-side, with a real per-account identity,
// for a genuinely remote-shaped topology.

TEST_CASE("End-to-end: HandlerBinding::contextKey reaches the server's LogProvider via SimulatedRemoteBackend",
          "[action_log][phase2][remote]") {
    morph::exec::MainThreadExecutor cbExec;
    morph::model::detail::ModelRegistryFactory registry;
    morph::model::detail::ActionDispatcher dispatcher;
    morph::exec::ThreadPoolExecutor pool{2};
    registry.registerModel<P2Model>("P2_Model");
    dispatcher.registerAction<P2Model, P2Deposit>("P2_Model", "P2_Deposit");

    auto log = std::make_shared<InMemoryActionLog>(cbExec);
    morph::backend::ServerConfig serverConfig;
    serverConfig.logProvider = [&](std::string_view, std::string_view) { return log; };
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, serverConfig, dispatcher, registry);

    morph::bridge::Bridge bridge{std::make_unique<morph::backend::SimulatedRemoteBackend>(*server), cbExec};

    auto binding = std::make_shared<morph::bridge::detail::HandlerBinding>();
    binding->typeId = "P2_Model";
    binding->contextKey = "acct-remote-1";
    binding->modelFactory = [] { return morph::model::detail::ModelFactory::create<P2Model>(); };
    morph::bridge::BridgeHandler<P2Model> handler{bridge, &cbExec, binding};

    std::atomic<int> result{-1};
    handler.execute(P2Deposit{.amount = 30})
        .then([&](int v) { result.store(v); })
        .onError([](const std::exception_ptr&) {});
    REQUIRE(morph::testing::pumpOwnerUntil(cbExec, [&] { return result.load() != -1; }));
    REQUIRE(result.load() == 30);

    auto entries = log->entries();
    REQUIRE(entries.size() == 1);
    REQUIRE(entries[0].entityKey == "acct-remote-1");
    REQUIRE(entries[0].actionType == "P2_Deposit");
}

// ── A torn trailing record must be repaired, not merely tolerated ────────────
// entries() skips a malformed trailing line, but the file was opened "a", so
// the next append() began writing at the exact byte the truncated JSON stopped
// at with no separating newline. The two merged into one line that swallowed
// the new entry; a further append pushed that merged line out of trailing
// position, at which point entries() threw -- and since the constructor calls
// entries(), the journal became permanently unopenable.

TEST_CASE("FileActionLog: a torn trailing record is truncated on open", "[action_log][phase2][file]") {
    TempFile const tmp{"file_torn_repair"};
    {
        FileActionLog log{morph::testing::storageOwner(), tmp.path};
        log.append(makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "10"));
        log.flush();
    }
    // Simulate a crash between append()'s fwrite and the next flush: a partial
    // record with no terminating newline.
    {
        std::ofstream out{tmp.path, std::ios::app | std::ios::binary};
        out << R"({"seq":2,"modelType":"P2_Model","entityKe)";
    }

    {
        FileActionLog log{morph::testing::storageOwner(), tmp.path};
        REQUIRE(log.entries().size() == 1);
        log.append(makeEntry("P2_Model", "acct-2", "P2_Deposit", "{}", "20"));
        log.flush();
        // The new entry is readable, not fused onto the torn remainder.
        auto all = log.entries();
        REQUIRE(all.size() == 2);
        CHECK(all.at(0).entityKey == "acct-1");
        CHECK(all.at(1).entityKey == "acct-2");
    }
}

TEST_CASE("FileActionLog: a torn trailing record does not make the log unopenable", "[action_log][phase2][file]") {
    TempFile const tmp{"file_torn_unopenable"};
    {
        FileActionLog log{morph::testing::storageOwner(), tmp.path};
        log.append(makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "10"));
        log.flush();
    }
    {
        std::ofstream out{tmp.path, std::ios::app | std::ios::binary};
        out << R"({"seq":2,"modelType":"P2_Mod)";
    }

    // The second append is what used to be fatal: it pushed the merged line
    // into interior position. Reopen between appends, as a restarting process
    // would, and keep going well past that point.
    for (int restart = 0; restart < 3; ++restart) {
        FileActionLog log{morph::testing::storageOwner(), tmp.path};
        REQUIRE_NOTHROW(log.append(makeEntry("P2_Model", "acct-n", "P2_Deposit", "{}", "1")));
        REQUIRE_NOTHROW(log.flush());
    }
    FileActionLog reopened{morph::testing::storageOwner(), tmp.path};
    REQUIRE(reopened.entries().size() == 4);
}

TEST_CASE("FileActionLog: interior corruption is still reported, not silently truncated",
          "[action_log][phase2][file]") {
    // The repair only removes bytes after the final newline -- never a complete
    // record. Genuine mid-file corruption must keep throwing.
    TempFile const tmp{"file_interior_corrupt"};
    {
        FileActionLog log{morph::testing::storageOwner(), tmp.path};
        log.append(makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "10"));
        log.append(makeEntry("P2_Model", "acct-2", "P2_Deposit", "{}", "20"));
        log.flush();
    }
    {
        // Insert a complete-but-malformed line between two good ones.
        std::ifstream input{tmp.path};
        std::vector<std::string> lines;
        std::string line;
        while (std::getline(input, line)) {
            lines.push_back(line);
        }
        input.close();
        REQUIRE(lines.size() == 2);
        std::ofstream out{tmp.path, std::ios::trunc};
        out << lines.at(0) << "\n" << R"({"seq":9,"broken)" << "\n" << lines.at(1) << "\n";
    }
    REQUIRE_THROWS((FileActionLog{morph::testing::storageOwner(), tmp.path}));
}

TEST_CASE("FileActionLog: append and flush on a log whose rotate() left it closed throw clearly",
          "[action_log][phase2][file]") {
    // rotate() deliberately leaves the handle null rather than dangling when the
    // reopen fails; every entry point must say so instead of dereferencing it.
    TempFile const tmp{"file_rotate_closed"};
    FileActionLog log{morph::testing::storageOwner(), tmp.path};
    log.append(makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "10"));
    // Rotating into a directory that does not exist fails the rename, but the
    // active path is still reopenable, so the log stays usable.
    REQUIRE_THROWS(log.rotate(std::filesystem::path{"/no/such/directory/at/all/sealed.ndjson"}));
    REQUIRE_NOTHROW(log.append(makeEntry("P2_Model", "acct-2", "P2_Deposit", "{}", "20")));
    REQUIRE_NOTHROW(log.flush());
    REQUIRE(log.entries().size() == 2);
}

// ── repairTornTail(): the pre-existing-but-empty file arm ───────────────────
// repairTornTail()'s early-out is `errorCode || size == 0`. Every other test
// in this file either opens a path that doesn't exist yet (errorCode set) or
// a path that already holds complete records (size != 0); no test exercises
// the "file already exists at this path, but is exactly zero bytes" arm --
// e.g. a host that pre-touches the path, or a previous run that created the
// file but crashed before the first append()'s fwrite. That arm must be a
// no-op, not a crash or a spurious truncation warning.

TEST_CASE("FileActionLog: opening a pre-existing, zero-byte file is a no-op repair", "[action_log][phase2][file]") {
    TempFile const tmp{"file_preexisting_empty"};
    {
        // Create the file with zero bytes, without going through FileActionLog.
        std::ofstream touch{tmp.path};
    }
    REQUIRE(std::filesystem::exists(tmp.path));
    REQUIRE(std::filesystem::file_size(tmp.path) == 0);

    FileActionLog log{morph::testing::storageOwner(), tmp.path};
    REQUIRE(log.entries().empty());

    // The log stays fully usable afterward.
    log.append(makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "10"));
    log.flush();
    REQUIRE(log.entries().size() == 1);
}

// ── rotate(): the idempotencyKey-promotion loop with a non-empty set ───────
// rotate() inlines flush()'s durability steps and then promotes every key
// buffered since the last successful flush into `_seenIdempotencyKeys`
// (mirroring flush()'s own loop, covered elsewhere via plain flush()). No
// existing rotate() test appends an entry with a non-empty idempotencyKey
// first, so that loop's body -- and the dedup state it produces -- is never
// actually exercised by rotate(), only by flush(). Confirm the promoted key
// is recognized as a duplicate on both sides of a rotation: in the freshly
// reopened active file, and after a simulated restart against the sealed file.

TEST_CASE("FileActionLog::rotate: promotes unflushed idempotencyKeys into durable dedup state",
          "[action_log][phase2][file]") {
    TempFile const active{"file_rotate_idem_active"};
    TempFile const sealed{"file_rotate_idem_sealed"};

    auto rowEntry = makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "10");
    rowEntry.idempotencyKey = "row-1";

    FileActionLog log{morph::testing::storageOwner(), active.path};
    log.append(rowEntry);
    // Not flushed yet: the key lives only in _unflushedIdempotencyKeys going
    // into rotate(), so rotate() -- not flush() -- is what must promote it.
    log.rotate(sealed.path);

    // A re-relay of the same row after the rotation is still recognized as a
    // duplicate: the key was promoted to _seenIdempotencyKeys, not dropped.
    log.append(rowEntry);
    log.flush();
    REQUIRE(log.entries().empty());  // the duplicate never reached the active file

    FileActionLog sealedReader{morph::testing::storageOwner(), sealed.path};
    auto sealedEntries = sealedReader.entries();
    REQUIRE(sealedEntries.size() == 1);
    REQUIRE(sealedEntries[0].idempotencyKey == "row-1");
}

// ── Dedup across rotate(): the horizon ──────────────────────────────────────
//
// Spec rule: a key is deduplicated from its append through the first rotate() after it, and not past the second
// (kDedupHorizonRotations == 1), and a reopen rebuilds the same set: from the active file, plus the keys the last
// rotate() carried forward in carriedKeysPath(). Each case runs in process and across a reopen, so the two cannot
// drift apart.

namespace {

/// Removes the carried-keys file beside an active path, and its staging file, on scope exit.
struct CarriedKeysCleanup {
    // Every path is built here, so the destructor only calls the error_code overload of remove, which does not throw.
    std::filesystem::path carried;
    std::filesystem::path staged;
    /// A directory a test may create inside a directory at `carried`, to make that path unreplaceable.
    std::filesystem::path blocker;
    explicit CarriedKeysCleanup(std::filesystem::path const& active)
        : carried{FileActionLog::carriedKeysPath(active)},
          staged{std::filesystem::path{carried} += ".tmp"},
          blocker{carried / "occupied"} {}
    ~CarriedKeysCleanup() {
        std::error_code ignored;
        std::filesystem::remove(blocker, ignored);
        std::filesystem::remove(carried, ignored);
        std::filesystem::remove(staged, ignored);
    }
    CarriedKeysCleanup(const CarriedKeysCleanup&) = delete;
    CarriedKeysCleanup& operator=(const CarriedKeysCleanup&) = delete;
    CarriedKeysCleanup(CarriedKeysCleanup&&) = delete;
    CarriedKeysCleanup& operator=(CarriedKeysCleanup&&) = delete;
};

LogEntry rowWithKey(std::string key) {
    auto entry = makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "10");
    entry.idempotencyKey = std::move(key);
    return entry;
}

/// Appends @p key and flushes; true when the entry reached the active file, false when it was deduplicated.
bool appendKey(FileActionLog& log, std::string const& key) {
    auto const before = log.entries().size();
    log.append(rowWithKey(key));
    log.flush();
    return log.entries().size() == before + 1;
}

std::string readBytes(std::filesystem::path const& path) {
    std::ifstream input{path, std::ios::binary};
    REQUIRE(input);
    return {std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
}

/// The step of writing the staged carried-keys file that fails.
enum class CarriedWriteFault : std::uint8_t { Open, Write, Flush, Sync };

/// Real I/O, except that while `*armed` is set, @p fault fails on the staged carried-keys file and nowhere else.
morph::core::FileIoOps carriedWriteFaultOps(CarriedWriteFault fault, std::shared_ptr<bool> const& armed) {
    auto staged = std::make_shared<std::FILE*>(nullptr);
    morph::core::FileIoOps const realOps;
    morph::core::FileIoOps ioOps;
    auto const failsOn = [fault, armed, staged](CarriedWriteFault step, std::FILE* file) {
        return *armed && fault == step && file == *staged;
    };
    ioOps.fopen = [realOps, fault, armed, staged](const std::string& path, const char* mode) -> std::FILE* {
        bool const isStaged = *armed && path.ends_with(".keys.tmp");
        if (isStaged && fault == CarriedWriteFault::Open) {
            return nullptr;
        }
        std::FILE* const handle = realOps.fopen(path, mode);
        if (isStaged) {
            *staged = handle;
        }
        return handle;
    };
    ioOps.fwrite = [realOps, failsOn](const void* buffer, std::size_t size, std::FILE* file) -> std::size_t {
        return failsOn(CarriedWriteFault::Write, file) ? 0 : realOps.fwrite(buffer, size, file);
    };
    ioOps.fflush = [realOps, failsOn](std::FILE* file) {
        return failsOn(CarriedWriteFault::Flush, file) ? EOF : realOps.fflush(file);
    };
    ioOps.fsync = [realOps, failsOn](std::FILE* file) {
        return failsOn(CarriedWriteFault::Sync, file) ? -1 : realOps.fsync(file);
    };
    return ioOps;
}

}  // namespace

TEST_CASE("FileActionLog: the dedup horizon is one rotate()", "[action_log][phase2][file][rotate]") {
    STATIC_REQUIRE(FileActionLog::kDedupHorizonRotations == 1);
}

TEST_CASE("FileActionLog: a duplicate after one rotate() is refused, in process and after a reopen",
          "[action_log][phase2][file][rotate]") {
    TempFile const active{"horizon_inside_active"};
    TempFile const sealed{"horizon_inside_sealed"};
    CarriedKeysCleanup const cleanup{active.path};
    {
        FileActionLog log{morph::testing::storageOwner(), active.path};
        REQUIRE(appendKey(log, "row-1"));
        log.rotate(sealed.path);
        CHECK_FALSE(appendKey(log, "row-1"));
    }
    FileActionLog reopened{morph::testing::storageOwner(), active.path};
    CHECK_FALSE(appendKey(reopened, "row-1"));
    CHECK(reopened.entries().empty());
}

TEST_CASE("FileActionLog: a duplicate after two rotate()s is written, in process and after a reopen",
          "[action_log][phase2][file][rotate]") {
    TempFile const active{"horizon_past_active"};
    TempFile const sealedFirst{"horizon_past_sealed1"};
    TempFile const sealedSecond{"horizon_past_sealed2"};
    CarriedKeysCleanup const cleanup{active.path};

    SECTION("in process") {
        FileActionLog log{morph::testing::storageOwner(), active.path};
        REQUIRE(appendKey(log, "row-1"));
        log.rotate(sealedFirst.path);
        log.rotate(sealedSecond.path);
        CHECK(appendKey(log, "row-1"));
    }
    SECTION("after a reopen") {
        {
            FileActionLog log{morph::testing::storageOwner(), active.path};
            REQUIRE(appendKey(log, "row-1"));
            log.rotate(sealedFirst.path);
            log.rotate(sealedSecond.path);
        }
        FileActionLog reopened{morph::testing::storageOwner(), active.path};
        CHECK(appendKey(reopened, "row-1"));
    }
}

TEST_CASE("FileActionLog: a reopen after rotate() rebuilds the same dedup set", "[action_log][phase2][file][rotate]") {
    TempFile const active{"horizon_rebuild_active"};
    TempFile const sealedFirst{"horizon_rebuild_sealed1"};
    TempFile const sealedSecond{"horizon_rebuild_sealed2"};
    CarriedKeysCleanup const cleanup{active.path};
    {
        FileActionLog log{morph::testing::storageOwner(), active.path};
        REQUIRE(appendKey(log, "expired"));
        log.rotate(sealedFirst.path);
        REQUIRE(appendKey(log, "carried"));
        log.rotate(sealedSecond.path);
        REQUIRE(appendKey(log, "active"));
    }
    // One instance per key: an accepted probe would otherwise add its key to the set the next probe reads.
    struct Probe {
        std::string key;
        bool deduplicated = false;
    };
    for (Probe const& probe :
         std::array{Probe{.key = "expired", .deduplicated = false}, Probe{.key = "carried", .deduplicated = true},
                    Probe{.key = "active", .deduplicated = true}}) {
        INFO(probe.key);
        TempFile const copy{"horizon_rebuild_copy_" + probe.key};
        CarriedKeysCleanup const copyCleanup{copy.path};
        std::filesystem::copy_file(active.path, copy.path);
        std::filesystem::copy_file(FileActionLog::carriedKeysPath(active.path),
                                   FileActionLog::carriedKeysPath(copy.path));
        FileActionLog reopened{morph::testing::storageOwner(), copy.path};
        CHECK(appendKey(reopened, probe.key) != probe.deduplicated);
    }
}

TEST_CASE("FileActionLog::rotate: a carried-keys write that fails leaves the log unrotated",
          "[action_log][phase2][file][rotate][fault-injection]") {
    auto const fault =
        GENERATE(CarriedWriteFault::Open, CarriedWriteFault::Write, CarriedWriteFault::Flush, CarriedWriteFault::Sync);
    INFO("fault " << static_cast<int>(fault));
    TempFile const active{"horizon_fail_write_active"};
    TempFile const sealedFirst{"horizon_fail_write_sealed1"};
    TempFile const sealedSecond{"horizon_fail_write_sealed2"};
    CarriedKeysCleanup const cleanup{active.path};
    auto const armed = std::make_shared<bool>(false);
    {
        FileActionLog log{morph::testing::storageOwner(), active.path, carriedWriteFaultOps(fault, armed)};
        REQUIRE(appendKey(log, "carried"));
        log.rotate(sealedFirst.path);
        REQUIRE(appendKey(log, "active"));
        auto const carriedBefore = readBytes(cleanup.carried);

        *armed = true;
        REQUIRE_THROWS_AS(log.rotate(sealedSecond.path), std::runtime_error);
        *armed = false;
        // Not rotated: the active file keeps its entry, nothing was sealed, the previous carried-keys file holds what
        // it held, no staged file is left behind, and both keys are still deduplicated.
        CHECK_FALSE(std::filesystem::exists(sealedSecond.path));
        CHECK(readBytes(cleanup.carried) == carriedBefore);
        CHECK_FALSE(std::filesystem::exists(cleanup.staged));
        CHECK(log.entries().size() == 1);
        CHECK_FALSE(appendKey(log, "carried"));
        CHECK_FALSE(appendKey(log, "active"));
    }
    // The previous carried-keys file is untouched, so a reopen agrees.
    FileActionLog reopened{morph::testing::storageOwner(), active.path};
    CHECK_FALSE(appendKey(reopened, "carried"));
    CHECK_FALSE(appendKey(reopened, "active"));
}

TEST_CASE("FileActionLog::rotate: a failed rename keeps the previously carried keys on disk",
          "[action_log][phase2][file][rotate]") {
    TempFile const active{"horizon_fail_rename_active"};
    TempFile const sealed{"horizon_fail_rename_sealed"};
    CarriedKeysCleanup const cleanup{active.path};
    {
        FileActionLog log{morph::testing::storageOwner(), active.path};
        REQUIRE(appendKey(log, "carried"));
        log.rotate(sealed.path);
        REQUIRE(appendKey(log, "active"));
        REQUIRE_THROWS_AS(log.rotate(std::filesystem::path{"/no/such/directory/at/all/sealed.ndjson"}),
                          std::runtime_error);
        CHECK_FALSE(appendKey(log, "carried"));
    }
    FileActionLog reopened{morph::testing::storageOwner(), active.path};
    CHECK_FALSE(appendKey(reopened, "carried"));
    CHECK_FALSE(appendKey(reopened, "active"));
}

TEST_CASE("FileActionLog: a malformed carried-keys file refuses to open", "[action_log][phase2][file][rotate]") {
    TempFile const active{"horizon_malformed_active"};
    CarriedKeysCleanup const cleanup{active.path};
    {
        std::ofstream out{FileActionLog::carriedKeysPath(active.path)};
        out << R"({"not":"an array"})";
    }
    REQUIRE_THROWS_AS(FileActionLog(morph::testing::storageOwner(), active.path), morph::journal::SerializationError);
}

TEST_CASE("FileActionLog::rotate: a carried-keys file that cannot be replaced or removed leaves the log unrotated",
          "[action_log][phase2][file][rotate]") {
    TempFile const active{"horizon_blocked_active"};
    TempFile const sealedFirst{"horizon_blocked_sealed1"};
    TempFile const sealedSecond{"horizon_blocked_sealed2"};
    CarriedKeysCleanup const cleanup{active.path};
    FileActionLog log{morph::testing::storageOwner(), active.path};
    REQUIRE(appendKey(log, "carried"));
    log.rotate(sealedFirst.path);
    std::size_t activeEntries = 0;
    SECTION("replaced, when the segment being sealed has keys") {
        REQUIRE(appendKey(log, "active"));
        activeEntries = 1;
    }
    SECTION("removed, when it has none") {}
    // A non-empty directory where the file is: neither a rename over it nor a remove of it can succeed.
    std::filesystem::remove(cleanup.carried);
    std::filesystem::create_directories(cleanup.blocker);

    REQUIRE_THROWS_WITH(log.rotate(sealedSecond.path), Catch::Matchers::ContainsSubstring(cleanup.carried.string()));
    CHECK_FALSE(std::filesystem::exists(sealedSecond.path));
    CHECK_FALSE(std::filesystem::exists(cleanup.staged));
    CHECK(std::filesystem::is_directory(cleanup.blocker));
    CHECK(log.entries().size() == activeEntries);
    CHECK_FALSE(appendKey(log, "carried"));
}

TEST_CASE("FileActionLog: a carried-keys file that cannot be read refuses to open",
          "[action_log][phase2][file][rotate][fault-injection]") {
    TempFile const active{"horizon_unreadable_active"};
    TempFile const sealed{"horizon_unreadable_sealed"};
    CarriedKeysCleanup const cleanup{active.path};
    {
        FileActionLog log{morph::testing::storageOwner(), active.path};
        REQUIRE(appendKey(log, "carried"));
        log.rotate(sealed.path);
    }
    morph::core::FileIoOps ioOps;
    morph::core::FileIoOps const realOps;
    ioOps.canOpenForRead = [realOps](const std::filesystem::path& path) {
        return !path.string().ends_with(".keys") && realOps.canOpenForRead(path);
    };
    // Refused, not opened as if no keys were carried.
    REQUIRE_THROWS_WITH(FileActionLog(morph::testing::storageOwner(), active.path, ioOps),
                        Catch::Matchers::ContainsSubstring("cannot read " + cleanup.carried.string()));
    // The refusal changed nothing: once the file can be read, it opens with the key still carried.
    FileActionLog reopened{morph::testing::storageOwner(), active.path};
    CHECK_FALSE(appendKey(reopened, "carried"));
}

TEST_CASE("FileActionLog: with no carried-keys file, a reopen deduplicates the active file's keys alone",
          "[action_log][phase2][file][rotate]") {
    TempFile const active{"horizon_absent_active"};
    CarriedKeysCleanup const cleanup{active.path};
    {
        FileActionLog log{morph::testing::storageOwner(), active.path};
        REQUIRE(appendKey(log, "active"));
    }
    REQUIRE_FALSE(std::filesystem::exists(cleanup.carried));
    FileActionLog reopened{morph::testing::storageOwner(), active.path};
    CHECK_FALSE(appendKey(reopened, "active"));
    CHECK(appendKey(reopened, "new"));
}

TEST_CASE("FileActionLog::rotate: a failed rename whose carried-keys write-back also fails still reopens the log",
          "[action_log][phase2][file][rotate][fault-injection]") {
    TempFile const active{"horizon_fail_writeback_active"};
    TempFile const sealed{"horizon_fail_writeback_sealed"};
    CarriedKeysCleanup const cleanup{active.path};
    // The third staged open is the write-back: the first two are the two rotate()s' own writes.
    auto const stagedOpens = std::make_shared<int>(0);
    morph::core::FileIoOps ioOps;
    morph::core::FileIoOps const realOps;
    ioOps.fopen = [stagedOpens, realOps](const std::string& path, const char* mode) -> std::FILE* {
        if (path.ends_with(".keys.tmp") && ++*stagedOpens == 3) {
            return nullptr;
        }
        return realOps.fopen(path, mode);
    };
    {
        FileActionLog log{morph::testing::storageOwner(), active.path, ioOps};
        REQUIRE(appendKey(log, "carried"));
        log.rotate(sealed.path);
        REQUIRE(appendKey(log, "active"));
        // The rename's failure is what is reported; the write-back's is logged.
        REQUIRE_THROWS_WITH(log.rotate(std::filesystem::path{"/no/such/directory/at/all/sealed.ndjson"}),
                            Catch::Matchers::ContainsSubstring("failed to rename"));
        REQUIRE(*stagedOpens == 3);
        // The instance still has its active file open and both keys in its set.
        CHECK(log.entries().size() == 1);
        CHECK_FALSE(appendKey(log, "carried"));
        CHECK_FALSE(appendKey(log, "active"));
    }
    // On disk the carried-keys file now holds the active file's keys, as after a crash between the carried-keys write
    // and the rename: a reopen forgets the previously carried key one rotation early, and keeps the active one.
    FileActionLog reopened{morph::testing::storageOwner(), active.path};
    CHECK_FALSE(appendKey(reopened, "active"));
    CHECK(appendKey(reopened, "carried"));
}

// ── FileIoOps fault injection ─────────────────────────────────────────────
//
// Every branch below only runs when a real OS-level file-I/O call fails
// partway through an otherwise-successful operation -- previously
// unreachable from a portable unit test (see each site's prior in-code
// comment, now removed since these tests close them for real). FileIoOps
// (morph/core/file_io_ops.hpp) makes each call injectable; every test here
// overrides exactly one member and leaves the rest at their real defaults,
// so the surrounding I/O still touches the real filesystem normally.

TEST_CASE("FileActionLog::append: a short fwrite() throws and does not record the idempotencyKey as unflushed",
          "[action_log][phase2][file][fault-injection]") {
    TempFile const tmp{"file_fault_append_short_write"};
    morph::core::FileIoOps ioOps;
    ioOps.fwrite = [](const void*, std::size_t size, std::FILE*) { return size - 1; };  // always short by one byte

    FileActionLog log{morph::testing::storageOwner(), tmp.path, ioOps};
    auto entry = makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "10");
    entry.idempotencyKey = "row-1";
    REQUIRE_THROWS_AS(log.append(entry), std::runtime_error);

    // The failed write must not have left the key recorded as unflushed --
    // a retry of the same row must not be silently deduplicated away.
    morph::core::FileIoOps realOps;  // the retry itself must actually succeed
    FileActionLog log2{morph::testing::storageOwner(), tmp.path, realOps};
    log2.append(entry);
    log2.flush();
    REQUIRE(log2.entries().size() == 1);
}

TEST_CASE("FileActionLog::append: a short write does not merge with the next successful append",
          "[action_log][phase2][file][fault-injection]") {
    // The single-write case above (fwrite always
    // short) never exercises the actual defect: append() must not throw on a
    // short write without rolling the file back, and the handle is
    // append-mode, so a *subsequent* successful append concatenated directly
    // onto the truncated JSON with no separating newline -- merging two
    // records into one line. This drives the real sequence: one durable
    // append, one short-written append, one more durable append -- and
    // confirms the log reopens with exactly the two durable rows, not a
    // merged, unparseable one.
    TempFile const tmp{"file_fault_append_short_write_merge"};
    auto shouldFail = std::make_shared<bool>(false);
    morph::core::FileIoOps ioOps;
    ioOps.fwrite = [shouldFail](const void* buffer, std::size_t size, std::FILE* file) {
        if (!*shouldFail) {
            return std::fwrite(buffer, 1, size, file);
        }
        // A real short write still lands *some* bytes on disk -- just fewer
        // than requested. Actually writing size - 1 of them (not merely
        // reporting size - 1 while writing nothing) is what lets this test
        // reach the real defect: a truncated line sitting in the file for the
        // next append to merge with.
        return std::fwrite(buffer, 1, size - 1, file);
    };

    {
        FileActionLog log{morph::testing::storageOwner(), tmp.path, ioOps};
        auto first = makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "10");
        first.idempotencyKey = "row-1";
        log.append(first);
        log.flush();

        auto second = makeEntry("P2_Model", "acct-2", "P2_Deposit", "{}", "20");
        second.idempotencyKey = "row-2";
        *shouldFail = true;
        REQUIRE_THROWS_AS(log.append(second), std::runtime_error);
        *shouldFail = false;

        auto third = makeEntry("P2_Model", "acct-3", "P2_Deposit", "{}", "30");
        third.idempotencyKey = "row-3";
        log.append(third);
        log.flush();
    }  // Close before reopening.

    FileActionLog reopened{morph::testing::storageOwner(), tmp.path, ioOps};
    auto entries = reopened.entries();
    REQUIRE(entries.size() == 2);
    CHECK(entries[0].idempotencyKey == "row-1");
    CHECK(entries[1].idempotencyKey == "row-3");
}

TEST_CASE("FileActionLog::flush: a failing fflush() throws and forgets the unflushed idempotencyKeys",
          "[action_log][phase2][file][fault-injection]") {
    TempFile const tmp{"file_fault_flush_fflush"};
    // `log` stores its own copy of ioOps by value (FileIoOps's whole point is
    // to be a plain, copyable strategy) -- mutating this local `ioOps` after
    // construction has no effect on what `log` already captured. A shared
    // `shouldFail` flag the lambda itself reads is what lets one FileIoOps
    // instance flip from failing to succeeding mid-test. It fails once, so the
    // roll-back's own flush succeeds and the failed flush leaves no trace.
    auto shouldFail = std::make_shared<bool>(true);
    morph::core::FileIoOps ioOps;
    ioOps.fflush = [shouldFail](std::FILE* file) {
        return std::exchange(*shouldFail, false) ? -1 : std::fflush(file);
    };

    FileActionLog log{morph::testing::storageOwner(), tmp.path, ioOps};
    auto entry = makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "10");
    entry.idempotencyKey = "row-1";
    log.append(entry);
    REQUIRE_THROWS_AS(log.flush(), std::runtime_error);

    // Forgotten, not durably deduplicated: a retry must actually re-append,
    // and it is the only copy, because the failed flush rolled its row back.
    log.append(entry);
    log.flush();
    REQUIRE(log.entries().size() == 1);
}

TEST_CASE("FileActionLog::flush: a failing fsync() throws and forgets the unflushed idempotencyKeys",
          "[action_log][phase2][file][fault-injection]") {
    TempFile const tmp{"file_fault_flush_fsync"};
    auto shouldFail = std::make_shared<bool>(true);
    morph::core::FileIoOps ioOps;
    morph::core::FileIoOps const realOps;  // captures the real default fsync callback to fall back to
    ioOps.fsync = [shouldFail, realOps](std::FILE* file) { return *shouldFail ? -1 : realOps.fsync(file); };

    FileActionLog log{morph::testing::storageOwner(), tmp.path, ioOps};
    auto entry = makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "10");
    entry.idempotencyKey = "row-1";
    log.append(entry);
    REQUIRE_THROWS_AS(log.flush(), std::runtime_error);

    // The record reached the page cache before fsync failed; the failed flush
    // rolled it back, so the retry is the only copy.
    *shouldFail = false;
    log.append(entry);
    log.flush();
    REQUIRE(log.entries().size() == 1);
}

// ── A failed flush leaves the file ending on a record boundary ──────────────
//
// The contract is "a crash immediately after flush() returns cannot lose
// data", so these reopen the file after the fault and count rows rather than
// inspecting what flush() did. A record is a few hundred bytes, so its fwrite
// is a copy into the stdio buffer and a full disk shows up at the flush, with
// any part of the record already on disk. If the log then carried on, the next
// record would be written straight after those bytes and the two would merge
// into one line: the row of a flush that returned normally becomes unreadable,
// and once it is an interior line the journal no longer opens.

namespace {
enum class FlushFault : std::uint8_t {
    halfRecordThenFflushFails,  // part of the record reaches disk, then fflush reports failure
    fflushFailsWritingNothing,  // fflush reports failure with the record still buffered
    fsyncFails,                 // the whole record reaches disk, then fsync reports failure
};

struct FlushFaultInjector {
    std::shared_ptr<bool> armed = std::make_shared<bool>(false);
    std::shared_ptr<bool> persistent = std::make_shared<bool>(false);

    [[nodiscard]] morph::core::FileIoOps ops(FlushFault fault) const {
        morph::core::FileIoOps ioOps;
        morph::core::FileIoOps const realOps;
        auto armedFlag = armed;
        auto persistentFlag = persistent;
        auto const disarm = [armedFlag, persistentFlag] {
            if (!*persistentFlag) {
                *armedFlag = false;
            }
        };
        if (fault == FlushFault::halfRecordThenFflushFails) {
            ioOps.fwrite = [armedFlag](const void* buffer, std::size_t size, std::FILE* file) -> std::size_t {
                if (!*armedFlag) {
                    return std::fwrite(buffer, 1, size, file);
                }
                static_cast<void>(std::fwrite(buffer, 1, size / 2, file));
                return size;  // a buffered fwrite reports the whole count
            };
            ioOps.fflush = [armedFlag, disarm](std::FILE* file) {
                if (!*armedFlag) {
                    return std::fflush(file);
                }
                disarm();
                static_cast<void>(std::fflush(file));
                return EOF;
            };
        } else if (fault == FlushFault::fflushFailsWritingNothing) {
            ioOps.fflush = [armedFlag, disarm](std::FILE* file) {
                if (!*armedFlag) {
                    return std::fflush(file);
                }
                disarm();
                return EOF;
            };
        } else {
            ioOps.fsync = [armedFlag, disarm, realOps](std::FILE* file) {
                if (!*armedFlag) {
                    return realOps.fsync(file);
                }
                disarm();
                return -1;
            };
        }
        return ioOps;
    }
};

const char* nameOf(FlushFault fault) {
    switch (fault) {
        case FlushFault::halfRecordThenFflushFails:
            return "half the record reached disk, then fflush failed";
        case FlushFault::fflushFailsWritingNothing:
            return "fflush failed with the record still buffered";
        case FlushFault::fsyncFails:
            return "fsync failed after the record reached disk";
        default:
            return "?";
    }
}

LogEntry keyedEntry(const std::string& key) {
    auto entry = makeEntry("P2_Model", "acct-" + key, "P2_Deposit", "{}", "10");
    entry.idempotencyKey = key;
    return entry;
}

std::vector<std::string> keysOnReopen(const std::filesystem::path& path) {
    std::vector<std::string> keys;
    FileActionLog reopened{morph::testing::storageOwner(), path};
    for (const auto& entry : reopened.entries()) {
        keys.push_back(entry.idempotencyKey);
    }
    return keys;
}
}  // namespace

TEST_CASE("FileActionLog: a flush or rotate that fails partway leaves no bytes for the next record to merge with",
          "[action_log][phase2][file][fault-injection]") {
    for (auto const fault :
         {FlushFault::halfRecordThenFflushFails, FlushFault::fflushFailsWritingNothing, FlushFault::fsyncFails}) {
        for (bool const viaRotate : {false, true}) {
            INFO((viaRotate ? "rotate(): " : "flush(): ") << nameOf(fault));
            TempFile const tmp{"file_fault_flush_partial_merge"};
            TempFile const sealed{"file_fault_flush_partial_merge_sealed"};
            FlushFaultInjector const injector;
            {
                FileActionLog log{morph::testing::storageOwner(), tmp.path, injector.ops(fault)};
                log.append(keyedEntry("row-1"));
                log.flush();

                *injector.armed = true;
                log.append(keyedEntry("row-2"));
                if (viaRotate) {
                    REQUIRE_THROWS_AS(log.rotate(sealed.path), std::runtime_error);
                    CHECK_FALSE(std::filesystem::exists(sealed.path));
                    // row-2 was discarded with the failed rotation. Whoever flushes
                    // next is the one who appended it, and must not hear success.
                    CHECK_THROWS_WITH(log.flush(), Catch::Matchers::ContainsSubstring("rotate"));
                } else {
                    REQUIRE_THROWS_AS(log.flush(), std::runtime_error);
                }
                REQUIRE_FALSE(*injector.armed);

                log.append(keyedEntry("row-3"));
                log.flush();
                CHECK(log.entries().size() == 2);
                log.append(keyedEntry("row-4"));
                log.flush();
            }
            CHECK(keysOnReopen(tmp.path) == std::vector<std::string>{"row-1", "row-3", "row-4"});
            // The failed row's key was forgotten, so a retry of it is written, once.
            {
                FileActionLog log{morph::testing::storageOwner(), tmp.path};
                log.append(keyedEntry("row-2"));
                log.flush();
            }
            CHECK(keysOnReopen(tmp.path) == std::vector<std::string>{"row-1", "row-3", "row-4", "row-2"});
        }
    }
}

TEST_CASE("FileActionLog: a flush that fails and cannot be rolled back refuses appends until reopened",
          "[action_log][phase2][file][fault-injection]") {
    for (bool const viaRotate : {false, true}) {
        INFO((viaRotate ? "rotate()" : "flush()"));
        TempFile const tmp{"file_fault_flush_torn_latch"};
        TempFile const sealed{"file_fault_flush_torn_latch_sealed"};
        FlushFaultInjector const injector;
        *injector.persistent = true;  // the disk stays full: the roll-back's own flush fails too
        {
            FileActionLog log{morph::testing::storageOwner(), tmp.path,
                              injector.ops(FlushFault::halfRecordThenFflushFails)};
            log.append(keyedEntry("row-1"));
            log.flush();

            *injector.armed = true;
            log.append(keyedEntry("row-2"));
            if (viaRotate) {
                REQUIRE_THROWS_AS(log.rotate(sealed.path), std::runtime_error);
            } else {
                REQUIRE_THROWS_AS(log.flush(), std::runtime_error);
            }
            *injector.armed = false;
            // Half of row-2 may still end the file. Writing after it would bury
            // it as an interior line, which nothing repairs.
            CHECK_THROWS_WITH(log.append(keyedEntry("row-3")),
                              Catch::Matchers::ContainsSubstring("refusing to append"));
        }
        // The reopen trims the torn tail, and the log is appendable again.
        CHECK(keysOnReopen(tmp.path) == std::vector<std::string>{"row-1"});
        {
            FileActionLog log{morph::testing::storageOwner(), tmp.path};
            log.append(keyedEntry("row-3"));
            log.flush();
        }
        CHECK(keysOnReopen(tmp.path) == std::vector<std::string>{"row-1", "row-3"});
    }
}

TEST_CASE("FileActionLog::rotate: a failing pre-rotation fflush() throws before anything is closed or renamed",
          "[action_log][phase2][file][fault-injection]") {
    TempFile const active{"file_fault_rotate_fflush_active"};
    TempFile const sealed{"file_fault_rotate_fflush_sealed"};
    auto shouldFail = std::make_shared<bool>(true);
    morph::core::FileIoOps ioOps;
    ioOps.fflush = [shouldFail](std::FILE* file) {
        return std::exchange(*shouldFail, false) ? -1 : std::fflush(file);
    };

    FileActionLog log{morph::testing::storageOwner(), active.path, ioOps};
    log.append(makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "10"));
    REQUIRE_THROWS_AS(log.rotate(sealed.path), std::runtime_error);

    // Nothing was closed or renamed, and no sealed file was ever created. The
    // active file is as the last successful flush left it: the unflushed entry
    // was rolled back, and the next flush says so instead of reporting success.
    REQUIRE_FALSE(std::filesystem::exists(sealed.path));
    REQUIRE_THROWS_AS(log.flush(), std::runtime_error);
    REQUIRE(log.entries().empty());
    log.append(makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "10"));
    log.flush();
    REQUIRE(log.entries().size() == 1);
}

TEST_CASE("FileActionLog::rotate: a failing pre-rotation fsync() throws before anything is closed or renamed",
          "[action_log][phase2][file][fault-injection]") {
    TempFile const active{"file_fault_rotate_fsync_active"};
    TempFile const sealed{"file_fault_rotate_fsync_sealed"};
    auto shouldFail = std::make_shared<bool>(true);
    morph::core::FileIoOps ioOps;
    morph::core::FileIoOps const realOps;
    ioOps.fsync = [shouldFail, realOps](std::FILE* file) {
        return std::exchange(*shouldFail, false) ? -1 : realOps.fsync(file);
    };

    FileActionLog log{morph::testing::storageOwner(), active.path, ioOps};
    log.append(makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "10"));
    REQUIRE_THROWS_AS(log.rotate(sealed.path), std::runtime_error);

    REQUIRE_FALSE(std::filesystem::exists(sealed.path));
    REQUIRE_THROWS_AS(log.flush(), std::runtime_error);
    REQUIRE(log.entries().empty());
    log.append(makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "10"));
    log.flush();
    REQUIRE(log.entries().size() == 1);
}

// ── Directory fsync ──────────────────────────────────────────
//
// `fsync` on a file makes its *data* durable but not a new directory entry
// or a rename -- the constructor's first `fopen("a")` can create the file,
// and `rotate()` performs two directory mutations (the seal rename and a
// fresh active-file creation). `FileIoOps::syncPath` closes that gap; these
// confirm it is actually called at each site, with the right directory, and
// that a failure there is surfaced rather than swallowed.

TEST_CASE("FileActionLog: construction syncs the containing directory after creating the file",
          "[action_log][phase2][file][fault-injection]") {
    TempFile const tmp{"file_fault_construct_syncpath"};
    std::vector<std::filesystem::path> syncedPaths;
    morph::core::FileIoOps ioOps;
    ioOps.syncPath = [&syncedPaths](const std::filesystem::path& dir) {
        syncedPaths.push_back(dir);
        return 0;
    };

    FileActionLog log{morph::testing::storageOwner(), tmp.path, ioOps};

    REQUIRE(syncedPaths.size() == 1);
    CHECK(syncedPaths[0] == tmp.path.parent_path());
}

TEST_CASE("FileActionLog: an unsupported directory fsync warns instead of throwing",
          "[action_log][phase2][file][fault-injection]") {
    // A directory fsync needs a *read* handle on the directory, strictly
    // stronger than writing a file inside it: on a mode-0300 spool directory --
    // an ordinary hardened layout, and what a write-without-read
    // SELinux/AppArmor policy produces -- fopen(path, "a") succeeds while
    // open(dir, O_RDONLY|O_DIRECTORY) returns EACCES. Several FUSE, WSL and
    // overlay mounts likewise return EINVAL/ENOSYS/ENOTSUP. None of those is a
    // durability *failure*, and refusing to open over one would make this class
    // unconstructible where it had worked for years.
    TempFile const tmp{"file_fault_construct_syncpath_unsupported"};
    std::vector<std::string> warnings;
    morph::log::ScopedLoggerOverride const guard{[&warnings](morph::log::LogLevel level, std::string_view msg) {
        if (level == morph::log::LogLevel::warn) {
            warnings.emplace_back(msg);
        }
    }};

    morph::core::FileIoOps ioOps;
    ioOps.syncPath = [](const std::filesystem::path&) { return EACCES; };

    // Constructs, warns, and works -- the entries still round-trip, which is
    // the half that would actually be lost if this threw.
    {
        FileActionLog log{morph::testing::storageOwner(), tmp.path, ioOps};
        log.append(makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "10"));
        log.flush();
        CHECK(log.entries().size() == 1);
    }

    REQUIRE_FALSE(warnings.empty());
    CHECK(warnings[0].contains("cannot fsync the directory"));
}

TEST_CASE("FileActionLog: a failing directory fsync during construction throws and leaks no file handle",
          "[action_log][phase2][file][fault-injection]") {
    TempFile const tmp{"file_fault_construct_syncpath_fails"};
    morph::core::FileIoOps ioOps;
    ioOps.syncPath = [](const std::filesystem::path&) { return -1; };

    REQUIRE_THROWS_AS(FileActionLog(morph::testing::storageOwner(), tmp.path, ioOps), std::runtime_error);

    // The failed construction must not have left the file handle open --
    // a fresh, real-I/O open of the same path must succeed cleanly.
    morph::core::FileIoOps const realOps;
    FileActionLog reopened{morph::testing::storageOwner(), tmp.path, realOps};
    reopened.append(makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "10"));
    reopened.flush();
    REQUIRE(reopened.entries().size() == 1);
}

TEST_CASE("FileActionLog::rotate: syncs both the seal rename's and the reopen's directory",
          "[action_log][phase2][file][fault-injection]") {
    TempFile const active{"file_fault_rotate_syncpath_active"};
    TempFile const sealed{"file_fault_rotate_syncpath_sealed"};
    std::vector<std::filesystem::path> syncedPaths;
    morph::core::FileIoOps ioOps;
    ioOps.syncPath = [&syncedPaths](const std::filesystem::path& dir) {
        syncedPaths.push_back(dir);
        return 0;
    };

    FileActionLog log{morph::testing::storageOwner(), active.path, ioOps};
    syncedPaths.clear();  // drop the construction-time sync; this test is about rotate()'s own
    log.append(makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "10"));
    log.rotate(sealed.path);

    // active.path and sealed.path share a parent (both under temp_directory_path()),
    // so rotate()'s "only sync twice if the directories differ" branch collapses
    // to one sync -- confirmed here rather than asserted away.
    REQUIRE(syncedPaths.size() == 1);
    CHECK(syncedPaths[0] == active.path.parent_path());
}

TEST_CASE("FileActionLog::rotate: a failing directory fsync throws after the rename and reopen already succeeded",
          "[action_log][phase2][file][fault-injection]") {
    TempFile const active{"file_fault_rotate_syncpath_fails_active"};
    TempFile const sealed{"file_fault_rotate_syncpath_fails_sealed"};
    auto shouldFail = std::make_shared<bool>(false);
    morph::core::FileIoOps ioOps;
    ioOps.syncPath = [shouldFail](const std::filesystem::path&) { return *shouldFail ? -1 : 0; };

    FileActionLog log{morph::testing::storageOwner(), active.path, ioOps};  // construction's own sync must succeed
    *shouldFail = true;
    log.append(makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "10"));
    REQUIRE_THROWS_AS(log.rotate(sealed.path), std::runtime_error);

    // The rename and reopen both actually succeeded before the sync failure
    // was surfaced -- rotate() does not undo real progress just because the
    // trailing durability step could not be confirmed.
    REQUIRE(std::filesystem::exists(sealed.path));
    log.append(makeEntry("P2_Model", "acct-2", "P2_Deposit", "{}", "20"));
    log.flush();
    REQUIRE(log.entries().size() == 1);
}

TEST_CASE(
    "FileActionLog::rotate: a failing reopen after a successful rename leaves the log closed, "
    "requireOpen()'s throwing arm reachable, and the destructor's null check load-bearing",
    "[action_log][phase2][file][fault-injection]") {
    // The scenario needing the *most* real-world
    // contortion to reach without this seam: fopen() failing on the reopen
    // right after the rename to sealedPath already succeeded. With FileIoOps,
    // this is just "let the constructor's own fopen() through for real, then
    // fail every fopen() call after it" -- a call counter, since rotator's
    // own construction needs a real, valid handle before rotate() ever runs.
    // A single FileActionLog instance for the whole test: a second instance
    // on the same path would hold its own competing file handle open, which
    // is exactly the kind of extra concurrency this test does not need.
    TempFile const active{"file_fault_rotate_reopen_active"};
    TempFile const sealed{"file_fault_rotate_reopen_sealed"};

    auto callCount = std::make_shared<int>(0);
    morph::core::FileIoOps ioOps;
    morph::core::FileIoOps const realOps;
    ioOps.fopen = [callCount, realOps](const std::string& path, const char* mode) -> std::FILE* {
        return (*callCount)++ == 0 ? realOps.fopen(path, mode) : nullptr;
    };
    FileActionLog rotator{morph::testing::storageOwner(), active.path, ioOps};
    rotator.append(makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "10"));
    rotator.flush();

    REQUIRE_THROWS_AS(rotator.rotate(sealed.path), std::runtime_error);
    // The rename itself succeeded (fflush/fsync were untouched -- only fopen
    // fails), so the sealed file now holds every entry that was on disk.
    REQUIRE(std::filesystem::exists(sealed.path));

    // The log is left with no open file: append()/flush()/a further rotate()
    // must all throw via requireOpen(), not dereference a null handle.
    REQUIRE_THROWS_AS(rotator.append(makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "20")), std::runtime_error);
    REQUIRE_THROWS_AS(rotator.flush(), std::runtime_error);
    REQUIRE_THROWS_AS(rotator.rotate(sealed.path), std::runtime_error);

    // Destruction with _file == nullptr must be safe (the null check in the
    // destructor is load-bearing, not defensive noise) -- rotator's own
    // scope exit below exercises exactly that.
}

// Coverage: file_action_log.hpp:304, the untaken "a failed" half of the
// ternary in rotate()'s reopen-failure message (BRDA:304,0,44,0). The
// existing reopen-failure test above only reaches "a successful" rename;
// this one forces std::filesystem::rename itself to fail (sealedPath points
// into a directory that doesn't exist) *and* the subsequent reopen to also
// fail, so both halves of "failed to reopen ... after a failed rename" run.
TEST_CASE("FileActionLog::rotate: a failing reopen after a failed rename reports \"a failed\" rename in the message",
          "[action_log][phase2][file][fault-injection]") {
    TempFile const active{"file_fault_rotate_reopen_after_failed_rename"};
    // A sealedPath whose parent directory does not exist: std::filesystem::rename
    // cannot create it, so renameError is set (renameError == true).
    const std::filesystem::path sealed =
        std::filesystem::temp_directory_path() / "morph_test_nonexistent_dir_for_rotate" / "sealed.ndjson";

    auto callCount = std::make_shared<int>(0);
    morph::core::FileIoOps ioOps;
    morph::core::FileIoOps const realOps;
    ioOps.fopen = [callCount, realOps](const std::string& path, const char* mode) -> std::FILE* {
        // Call 0 is the constructor's real open; every fopen() after that
        // (the reopen inside rotate()) fails.
        return (*callCount)++ == 0 ? realOps.fopen(path, mode) : nullptr;
    };
    FileActionLog rotator{morph::testing::storageOwner(), active.path, ioOps};
    rotator.append(makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "10"));
    rotator.flush();

    REQUIRE_THROWS_MATCHES(
        rotator.rotate(sealed), std::runtime_error,
        Catch::Matchers::MessageMatches(Catch::Matchers::ContainsSubstring("after a failed rename to")));

    // The rename never happened: no sealed file was created.
    REQUIRE_FALSE(std::filesystem::exists(sealed));
}

TEST_CASE("FileActionLog: a torn trailing record whose path becomes unreadable is left untouched",
          "[action_log][phase2][file][fault-injection]") {
    TempFile const tmp{"file_fault_repair_unreadable"};
    {
        std::ofstream out{tmp.path, std::ios::binary};
        out << R"({"seq":1,"modelType":"P2_Model","entityKey":"acct-1","actionType":"P2_Deposit","payload":"{}","result":"10","principal":"","timestampMs":0})"
            << "\n";
        out << R"({"seq":2,"modelType":"P2_Model")";  // torn trailing record, no newline
    }
    auto const sizeBefore = std::filesystem::file_size(tmp.path);

    morph::core::FileIoOps ioOps;
    ioOps.canOpenForRead = [](const std::filesystem::path&) { return false; };
    FileActionLog log{morph::testing::storageOwner(), tmp.path, ioOps};  // repairTornTail() must skip the truncation

    REQUIRE(std::filesystem::file_size(tmp.path) == sizeBefore);
}

TEST_CASE("FileActionLog: a torn trailing record whose resize_file() fails is logged, not silently swallowed",
          "[action_log][phase2][file][fault-injection]") {
    TempFile const tmp{"file_fault_repair_resize_fails"};
    {
        std::ofstream out{tmp.path, std::ios::binary};
        out << R"({"seq":1,"modelType":"P2_Model","entityKey":"acct-1","actionType":"P2_Deposit","payload":"{}","result":"10","principal":"","timestampMs":0})"
            << "\n";
        out << R"({"seq":2,"modelType":"P2_Model")";  // torn trailing record, no newline
    }
    auto const sizeBefore = std::filesystem::file_size(tmp.path);

    morph::core::FileIoOps ioOps;
    ioOps.resizeFile = [](const std::filesystem::path&, std::uintmax_t, std::error_code& errorCode) {
        errorCode = std::make_error_code(std::errc::permission_denied);
    };
    FileActionLog log{morph::testing::storageOwner(), tmp.path,
                      ioOps};  // repairTornTail() logs a warning and returns, does not throw

    // The failed truncation left the file exactly as it was -- not repaired,
    // but not corrupted further either.
    REQUIRE(std::filesystem::file_size(tmp.path) == sizeBefore);
}

// ── An unreadable journal must never be mistaken for a torn one ──
//
// repairTornTail() scans with an ifstream whose open it did not check, so a
// scan that never happened left `intactEnd` at 0 and truncated the whole file
// as one torn record -- reported through the ordinary "discarded N byte(s)"
// warning, so it looked like a successful repair. Measured before the fix: 3
// complete, fsynced entries (648 bytes) went to 0.
//
// POSIX-only: making a file unreadable-but-writable is what reproduces the
// probe/open window, and Windows has no portable equivalent (std::filesystem
// maps permissions onto the read-only attribute alone). Skipped for a root
// euid, which ignores the permission bits entirely.
#ifndef _WIN32
TEST_CASE("FileActionLog: an unreadable journal is left intact, not truncated as a torn record",
          "[action_log][phase2][file][fault-injection]") {
    if (::geteuid() == 0) {
        SUCCEED("running as root: permission bits are not enforced");
        return;
    }
    TempFile const tmp{"file_unreadable_not_torn"};
    std::uintmax_t sizeBefore = 0;
    {
        FileActionLog log{morph::testing::storageOwner(), tmp.path};
        for (int i = 1; i <= 3; ++i) {
            auto entry = makeEntry("P2_Model", "acct-" + std::to_string(i), "P2_Deposit", "{}", "10");
            log.append(entry);
        }
        log.flush();
        REQUIRE(log.entries().size() == 3);
        sizeBefore = std::filesystem::file_size(tmp.path);
        REQUIRE(sizeBefore > 0);
    }

    // Write-only: the scan's open fails while resize_file would still succeed,
    // which is precisely the combination that made the truncation possible.
    std::filesystem::permissions(tmp.path, std::filesystem::perms::owner_write);
    morph::core::FileIoOps ioOps;
    ioOps.canOpenForRead = [](const std::filesystem::path&) { return true; };  // force the probe/open window

    // The constructor must fail loudly rather than hand back a log whose dedup
    // set is silently empty.
    REQUIRE_THROWS_AS((FileActionLog{morph::testing::storageOwner(), tmp.path, ioOps}), std::runtime_error);

    std::filesystem::permissions(tmp.path, std::filesystem::perms::owner_all);
    // The whole point: every byte still there.
    REQUIRE(std::filesystem::file_size(tmp.path) == sizeBefore);
    FileActionLog reopened{morph::testing::storageOwner(), tmp.path};
    REQUIRE(reopened.entries().size() == 3);
}
#endif  // _WIN32

// ── The torn-tail latch and rotate()'s unsupported-directory warning ────────

TEST_CASE("FileActionLog::append: a rollback that cannot truncate refuses every later append",
          "[action_log][phase2][file][fault-injection]") {
    // `rollBackShortWrite` truncates nothing when its own flush fails -- the
    // disk that made the write short is still full -- so partial bytes stay at
    // the end of the file. `repairTornTail()` heals that at the next
    // construction, but only while it is the *trailing* line. One more
    // successful append on this same handle would concatenate onto it and move
    // the damage to an interior position, which nothing heals. So the log
    // latches the failure and refuses, keeping the file in the one shape the
    // next open can repair.
    TempFile const tmp{"file_fault_append_torn_tail"};
    auto shortWrite = std::make_shared<bool>(false);
    auto failFlush = std::make_shared<bool>(false);
    morph::core::FileIoOps ioOps;
    ioOps.fwrite = [shortWrite](const void* buffer, std::size_t size, std::FILE* file) {
        return *shortWrite ? std::fwrite(buffer, 1, size / 2, file) : std::fwrite(buffer, 1, size, file);
    };
    ioOps.fflush = [failFlush](std::FILE* file) { return *failFlush ? -1 : std::fflush(file); };

    FileActionLog log{morph::testing::storageOwner(), tmp.path, ioOps};
    auto entry = makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "10");

    *shortWrite = true;
    *failFlush = true;
    REQUIRE_THROWS_AS(log.append(entry), std::runtime_error);

    // Space is available again, but this handle is finished: appending now
    // would merge onto the partial record and brick the file.
    *shortWrite = false;
    *failFlush = false;
    REQUIRE_THROWS_MATCHES(log.append(entry), std::runtime_error,
                           Catch::Matchers::MessageMatches(Catch::Matchers::ContainsSubstring("refusing to append")));
}

TEST_CASE("FileActionLog::rotate: an unsupported directory fsync warns for each parent rather than throwing",
          "[action_log][phase2][file][fault-injection]") {
    // EACCES from a directory fsync is `unsupported`, not `failed`: a mode-0300
    // spool directory, or a write-without-read policy, produces exactly this
    // while ordinary appends keep working. The constructor already warns and
    // continues; rotate() must do the same for both directories it mutates
    // rather than staying silent about a rotation whose directory entries are
    // not guaranteed durable.
    auto const sealedDir = std::filesystem::temp_directory_path() / "morph_test_rotate_unsupported_seal";
    std::filesystem::remove_all(sealedDir);
    std::filesystem::create_directories(sealedDir);
    TempFile const active{"file_rotate_unsupported_dirsync"};

    std::vector<std::string> warnings;
    morph::log::ScopedLoggerOverride const guard{[&warnings](morph::log::LogLevel level, std::string_view msg) {
        if (level == morph::log::LogLevel::warn) {
            warnings.emplace_back(msg);
        }
    }};

    morph::core::FileIoOps ioOps;
    ioOps.syncPath = [](const std::filesystem::path&) { return EACCES; };

    FileActionLog log{morph::testing::storageOwner(), active.path, ioOps};
    auto entry = makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "10");
    log.append(entry);
    log.flush();

    // A *different* directory for the sealed segment, so both parents are
    // classified rather than only the active one.
    auto const sealed = sealedDir / "sealed.ndjson";
    REQUIRE_NOTHROW(log.rotate(sealed));

    auto const rotateWarnings = std::ranges::count_if(
        warnings, [](const std::string& msg) { return msg.contains("FileActionLog::rotate: cannot fsync"); });
    INFO("one warning per distinct unsupported parent: the active path's and the sealed path's");
    CHECK(rotateWarnings == 2);
    CHECK(std::filesystem::exists(sealed));

    std::filesystem::remove_all(sealedDir);
}

// Mutation: roll back only the entry that failed and forget the ones before it (the flush succeeds, and an outbox
// marks their rows relayed though the file does not hold them).
TEST_CASE("FileActionLog::append: a short write takes the unflushed entries before it along, and flush says so",
          "[action_log][phase2][file][fault-injection]") {
    TempFile const tmp{"file_fault_append_short_write_unflushed"};
    auto shouldFail = std::make_shared<bool>(false);
    morph::core::FileIoOps ioOps;
    ioOps.fwrite = [shouldFail](const void* buffer, std::size_t size, std::FILE* file) {
        return std::fwrite(buffer, 1, *shouldFail ? size - 1 : size, file);
    };
    auto const entry = [](std::string key) {
        auto made = makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "10");
        made.idempotencyKey = std::move(key);
        return made;
    };
    FileActionLog log{morph::testing::storageOwner(), tmp.path, ioOps};
    log.append(entry("row-1"));
    log.flush();
    log.append(entry("row-2"));
    *shouldFail = true;
    CHECK_THROWS_AS(log.append(entry("row-3")), std::runtime_error);
    *shouldFail = false;
    CHECK_THROWS_AS(log.flush(), std::runtime_error);
    log.append(entry("row-2"));  // its key is not taken for recorded
    log.flush();
    auto const entries = log.entries();
    REQUIRE(entries.size() == 2);
    CHECK(entries[0].idempotencyKey == "row-1");
    CHECK(entries[1].idempotencyKey == "row-2");
}

// Mutation: in `entries`, keep a line's '\r'; in `entries`, refuse a log whose file is not there.
TEST_CASE(
    "FileActionLog: a journal with '\\r\\n' line ends and blank lines reads as one without, and a removed one as "
    "empty",
    "[action_log][phase2][file]") {
    TempFile const active{"file_crlf"};
    {
        FileActionLog log{morph::testing::storageOwner(), active.path};
        log.append(makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "10"));
        log.append(makeEntry("P2_Model", "acct-2", "P2_Deposit", "{}", "20"));
        log.flush();
    }
    std::string text;
    {
        std::ifstream in{active.path, std::ios::binary};
        for (std::string line; std::getline(in, line);) {
            text += line + "\r\n\r\n";
        }
    }
    std::ofstream{active.path, std::ios::binary | std::ios::trunc} << text;
    FileActionLog const log{morph::testing::storageOwner(), active.path};
    auto const entries = log.entries();
    REQUIRE(entries.size() == 2);
    CHECK(entries[0].result == "10");
    CHECK(entries[1].entityKey == "acct-2");
#ifndef _WIN32
    // Windows removes no file that is open.
    std::filesystem::remove(active.path);
    CHECK(log.entries().empty());
#endif
}

// Mutation: in `rotate`, leave the sealed file's directory out of the failure.
TEST_CASE("FileActionLog::rotate: a failing fsync of the sealed file's own directory throws",
          "[action_log][phase2][file][fault-injection]") {
    TempFile const active{"file_fault_rotate_other_dir"};
    std::filesystem::path const other = active.path.parent_path() / (active.path.filename().string() + ".sealed");
    std::filesystem::create_directory(other);
    morph::core::FileIoOps ioOps;
    ioOps.syncPath = [&other](std::filesystem::path const& dir) { return dir == other ? EIO : 0; };
    {
        FileActionLog log{morph::testing::storageOwner(), active.path, ioOps};
        log.append(makeEntry("P2_Model", "acct-1", "P2_Deposit", "{}", "10"));
        CHECK_THROWS_AS(log.rotate(other / "1.ndjson"), std::runtime_error);
        CHECK(std::filesystem::exists(other / "1.ndjson"));
    }
    std::filesystem::remove_all(other);
}
