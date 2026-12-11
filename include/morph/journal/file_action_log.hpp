// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../attributes.hpp"
#include "../core/completion.hpp"
#include "../core/detail/owned_state.hpp"
#include "../core/executor.hpp"
#include "../core/file_io_ops.hpp"
#include "../core/logger.hpp"
#include "../core/profiler.hpp"
#include "action_log.hpp"
#include "action_log_json.hpp"

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace morph::journal {

/// @brief Append-only, newline-delimited-JSON `IActionLog` backed by a local file.
///
/// Each entry is written as one `journal::toJson`-encoded line. `flush()` flushes
/// the C stdio buffer and then issues a real fsync (POSIX `fsync` / Windows
/// `_commit`), so a crash immediately after `flush()` returns cannot lose data —
/// this is the "local file" sink from the original request, and the natural
/// target for `SessionLog::checkpoint()` at a "Save" action. Dedups `append()` on
/// a non-empty `LogEntry::idempotencyKey`, rebuilding the seen-key set from disk
/// at open time — see `IActionLog`'s class docs and the constructor's docs.
///
/// @par Process-local `seq`
/// Like `InMemoryActionLog`, `seq` is assigned fresh per process instance — it
/// does not resume from the highest `seq` already on disk if the file is
/// reopened. Entries remain correctly ordered on disk regardless (append-only),
/// but `seq` alone is not a cross-restart unique key; use `entries()`' natural
/// file order for that.
///
/// @par One owner
/// The file handle and the dedup state belong to the executor given at
/// construction, which must run one task at a time. `append()` runs there —
/// at once when called on it, posted from anywhere else (a model's strand) —
/// so appends from many threads reach the file one at a time, in the order
/// the owner runs them. `flush()`, `entries()` and `rotate()` run only there;
/// a caller elsewhere uses `flush(replyExec)` and `entries(replyExec, key)`.
/// Not safe for multiple processes to append to the same path concurrently.
/// See `docs/spec/journal/journal.md`, "One owner".
///
/// @par Rotation
/// `rotate()` seals the active file (rename to a host-chosen path) and
/// reopens a fresh, empty one at the original path — the seam a host uses to
/// implement its own retention policy. See `rotate()`'s own docs.
class FileActionLog : public IActionLog {
public:
    using IActionLog::entries;
    using IActionLog::flush;

    /// @brief Opens (creating if necessary) @p path for appending, owned by @p owner.
    ///
    /// Also rebuilds the `idempotencyKey` dedup set (see `append()`) from
    /// whatever is already on disk at @p path — an O(n) scan of the existing
    /// file's contents, paid once here, not on every `append()`. Runs on the
    /// constructing thread, before anything else can reach the log.
    /// @param owner The executor every access runs on; must run one task at a
    ///        time. Borrowed: it must outlive this log and run what it posts.
    /// @param path File to append entries to.
    /// @param ioOps Injectable file-I/O primitives; defaults to the real
    ///        syscalls. Test-only seam — see `morph::core::FileIoOps`'s own
    ///        docs — for forcing the failure branches that need a real
    ///        OS-level I/O error to reach.
    /// @throws std::runtime_error if the file cannot be opened.
    /// @throws SerializationError if an existing file at @p path has a malformed
    ///         *interior* line (a malformed trailing line is tolerated — see
    ///         `entries()`).
    FileActionLog(::morph::exec::IExecutor& owner MORPH_LIFETIMEBOUND, std::filesystem::path path,
                  ::morph::core::FileIoOps ioOps = {})
        : _owned{owner, std::make_shared<State>(std::move(path), std::move(ioOps))} {}

    ~FileActionLog() override = default;

    FileActionLog(const FileActionLog&) = delete;
    FileActionLog& operator=(const FileActionLog&) = delete;
    FileActionLog(FileActionLog&&) = delete;
    FileActionLog& operator=(FileActionLog&&) = delete;

    /// @brief Appends @p entry as one JSON line, on the owner. Buffered until `flush()`.
    ///
    /// The entry's `idempotencyKey` is only remembered as *seen* once `flush()`
    /// confirms it reached the disk (see `flush()`), so a write that fails is
    /// still retryable. Recording the key up front — before the bytes were
    /// durable — silently deduplicated the retry of a row that was never
    /// written, turning a transient I/O error into permanent data loss.
    ///
    /// Called off the owner, the write is posted there and this returns at
    /// once. A posted write that fails is logged, and the next `flush()`
    /// throws for it: the entry did not reach the backend.
    ///
    /// @param entry Entry to append; `seq` is overwritten regardless of the input value.
    /// @throws std::runtime_error, on the owner, if the write fails, or if the
    ///         log has no open file (only reachable after a `rotate()` that
    ///         failed to reopen).
    void append(LogEntry entry) override {
        if (_owned.here()) {
            _owned.read("FileActionLog::append").append(std::move(entry));
            return;
        }
        _owned.apply("FileActionLog::append", [entry = std::move(entry)](State& state) mutable {
            try {
                state.append(std::move(entry));
            } catch (const std::exception& exc) {
                state.notePostedFailure(exc.what());
                throw;
            }
        });
    }

    /// @brief Flushes stdio's buffer, then fsyncs the file descriptor. On the owner.
    ///
    /// Throws rather than returning a status because the interface is
    /// `void`-returning and the failure is not one a caller may ignore:
    /// `OutboxRelay::relay()` calls `markRelayed()` immediately after this, and
    /// on a silent failure would record rows as relayed in the model's own store
    /// while nothing reached the durable sink — the rows are then gone from the
    /// outbox and absent from the log. Throwing aborts `relay()` before
    /// `markRelayed`, leaving the batch to be retried.
    ///
    /// On failure every entry appended since the last successful flush is
    /// rolled back off the file, and their keys are forgotten, so a retry
    /// writes them again instead of being deduplicated away. The roll-back is
    /// what keeps the next append from being written straight after a partly
    /// written record and merging with it into one unreadable line. If the
    /// file cannot be truncated (the roll-back's own flush fails too), every
    /// later `append()` is refused until the log is reopened, which repairs
    /// the torn tail.
    ///
    /// Reported here too, after the rest is made durable: a write posted from
    /// another thread that failed since the last flush, and entries a failed
    /// `rotate()` rolled back. Neither is on disk.
    ///
    /// @throws std::runtime_error if the buffer flush or the fsync fails, if a
    ///         posted append failed or a `rotate()` rolled entries back since
    ///         the last flush, or if the log has no open file.
    void flush() override { _owned.read("FileActionLog::flush").flush(); }

    /// @brief Re-reads the file from disk and decodes every line. On the owner.
    ///
    /// Reads whatever is currently on disk, including anything written but not
    /// yet `flush()`ed if the platform's stdio buffering has already handed it
    /// to the OS — callers that need a guaranteed-durable view should `flush()`
    /// first.
    /// @param entityKey If non-empty, restricts the result to that entity's entries.
    /// @return Matching entries, in on-disk (append) order.
    [[nodiscard]] std::vector<LogEntry> entries(std::string_view entityKey = {}) const override {
        return _owned.read("FileActionLog::entries").entries(entityKey);
    }

    /// @brief The executor given at construction.
    /// @return The owner.
    [[nodiscard]] ::morph::exec::IExecutor* owner() const noexcept override { return &_owned.owner(); }

    /// @brief Seals the active file and reopens a fresh, empty one at the same
    ///        path. On the owner.
    ///
    /// Flushes (`fflush` + `fsync`/`_commit`) and closes the current active
    /// file, renames it to @p sealedPath, then reopens a fresh, empty active
    /// file at the original path. It runs on the owner, as every `append()`
    /// does, so no append is ever split across the sealed and the new active
    /// file. `entries()` keeps reading only the (post-rotation, empty) active
    /// file; composing full history across a rotation is a host-side recipe
    /// (concatenate each sealed segment's `entries()` oldest-to-newest, then the
    /// active file's), not a new API.
    ///
    /// @par Crash safety
    /// The rename is a single atomic filesystem operation. A crash before it
    /// completes leaves the pre-rotation active file untouched, as if
    /// `rotate()` was never called; a crash after leaves the sealed file plus
    /// a freshly recreated, empty active file. Either way no line is ever torn
    /// across the two files, so the existing torn-line rule keeps applying
    /// independently per file.
    ///
    /// @param sealedPath Destination path for the sealed segment. Platform
    ///        `rename` semantics decide what happens if a filesystem entry
    ///        already exists there (POSIX silently replaces it) — pass a path
    ///        that does not collide with an existing segment.
    /// @throws std::runtime_error if the pre-rotation flush/fsync fails (raised
    ///         before anything is closed or renamed, so no segment is ever
    ///         sealed around entries that never reached the disk; the entries
    ///         appended since the last flush are rolled back as a failed
    ///         `flush()` does, and the next `flush()` reports them); if renaming
    ///         to @p sealedPath fails — in that case the *original* active file
    ///         is reopened in place (still holding every entry recorded before
    ///         the call, so no data is lost; the rotation simply did not
    ///         happen) — or if reopening the active path afterward fails
    ///         outright (only possible if the rename itself succeeded and the
    ///         original path's directory then became unwritable). After that
    ///         last case the log has no open file: `append()`, `flush()`, and a
    ///         further `rotate()` all throw with that diagnosis rather than
    ///         dereferencing a null handle, and destruction is still safe.
    void rotate(const std::filesystem::path& sealedPath) { _owned.read("FileActionLog::rotate").rotate(sealedPath); }

protected:
    /// @brief Reads the file on the owner, delivered on @p replyExec.
    /// @param replyExec Where the answer is delivered.
    /// @param entityKey If non-empty, restricts the result to that entity's entries.
    /// @return The matching entries, or the read's error.
    [[nodiscard]] ::morph::async::Completion<std::vector<LogEntry>> askEntries(::morph::exec::IExecutor& replyExec,
                                                                               std::string entityKey) const override {
        return _owned.ask<std::vector<LogEntry>>(
            "FileActionLog::entries", replyExec,
            [entityKey = std::move(entityKey)](State& state) { return state.entries(entityKey); });
    }

    /// @brief Flushes on the owner, answered on @p replyExec.
    /// @param replyExec Where the answer is delivered.
    /// @return `true` once durable, or the flush's error.
    [[nodiscard]] ::morph::async::Completion<bool> askFlush(::morph::exec::IExecutor& replyExec) override {
        return _owned.ask<bool>("FileActionLog::flush", replyExec, [](State& state) {
            state.flush();
            return true;
        });
    }

private:
    /// The file and everything kept about it; touched only on the owner once
    /// the constructor has returned. Closes the file when the last task that
    /// holds it, or the log, lets go.
    class State {
    public:
        State(std::filesystem::path path, ::morph::core::FileIoOps ioOps)
            : _path{std::move(path)}, _io{std::move(ioOps)} {
            // Discard a torn trailing record before anything else touches the file.
            // The file is opened "a", so the next append() would otherwise start
            // writing at the exact byte the truncated JSON stopped at, with no
            // separating newline: the two would merge into one line that swallows
            // the new entry, and once a *further* append pushes that merged line out
            // of trailing position, entries()' tolerance no longer applies and it
            // throws -- from this very constructor, leaving the journal permanently
            // unopenable. FileOfflineQueue heals the same damage in compact(); this
            // is FileActionLog's equivalent.
            ::morph::core::repairTornTail(_io, _path, "FileActionLog");

            // Rebuild the idempotencyKey dedup set from whatever is already durably on
            // disk, so a re-relayed outbox row is recognised even after this process
            // restarts (not just within one FileActionLog instance's lifetime). Reuses
            // entries()'s existing torn-trailing-line tolerance; a malformed *interior*
            // line still throws SerializationError here, same as calling entries()
            // directly would (see entries()'s docs).
            //
            // Done before _file is opened: entries() reads through its own
            // std::ifstream, independent of _file, so a throw here leaves no file
            // handle open. Opening _file first and rebuilding the dedup set after
            // would leak it on this path -- the constructor never completes, so
            // the destructor never runs to close what fopen() already opened.
            for (const auto& existing : entries({})) {
                if (!existing.idempotencyKey.empty()) {
                    _seenIdempotencyKeys.insert(existing.idempotencyKey);
                }
            }
            _file = _io.fopen(_path.string(), "a");
            ::morph::core::positionAtEnd(_file);
            if (_file == nullptr) {
                throw std::runtime_error("FileActionLog: failed to open " + _path.string());
            }
            _durableEnd = ::morph::core::wideFtell(_file);
            // "a" mode creates the file if it did not already exist -- a fresh
            // directory entry that `_file`'s own later fsyncs never make durable.
            // Unconditional: harmless when the file already existed,
            // since syncing an unchanged directory is a cheap no-op: a failure
            // here is surfaced rather than swallowed, the same discipline
            // `flush()`/`rotate()` already apply to the file-content fsync.
            // `_file` is closed first -- this constructor never completes, so
            // ~State() never runs to close what fopen() already opened.
            // A directory fsync needs a *read* handle on the directory, a strictly
            // stronger permission than writing a file inside it, and several mounts
            // cannot do it at all -- see classifyDirectorySync(). Neither is a
            // durability failure, and neither is worth refusing to open over.
            auto const dirSync = ::morph::core::classifyDirectorySync(_io.syncPath(_path.parent_path()));
            if (dirSync == ::morph::core::DirectorySync::failed) {
                // NOLINTNEXTLINE(cert-err33-c, cppcoreguidelines-owning-memory) — about to rethrow, nothing to report a close failure to
                std::fclose(_file);
                _file = nullptr;
                throw std::runtime_error("FileActionLog: failed to fsync directory after creating " + _path.string());
            }
            if (dirSync == ::morph::core::DirectorySync::unsupported) {
                ::morph::log::logWarn(
                    "FileActionLog: cannot fsync the directory containing {}; the log's contents are still fsynced, "
                    "but its directory entry is only as durable as this filesystem makes it",
                    _path.string());
            }
        }

        /// `_file` is normally non-null: the constructor either finishes with a
        /// valid handle or throws before completing, and copy/move are
        /// deleted. The one exception is a `rotate()` whose reopen failed after
        /// the rename succeeded — it throws with the handle left null rather
        /// than dangling, so the null check here is load-bearing.
        ~State() {
            if (_file != nullptr) {
                // Destructor context: there is nothing to propagate a failure to.
                // NOLINTNEXTLINE(cert-err33-c, cppcoreguidelines-owning-memory)
                std::fclose(_file);
            }
        }

        State(const State&) = delete;
        State& operator=(const State&) = delete;
        State(State&&) = delete;
        State& operator=(State&&) = delete;

        void append(LogEntry entry) {
            MORPH_ZONE("FileActionLog::append");
            requireOpen("append");
            if (_tornTail) {
                throw std::runtime_error("FileActionLog::append: refusing to append to " + _path.string() +
                                         " after a failed write that could not be rolled back; reopen the log to "
                                         "have it repaired");
            }
            if (!entry.idempotencyKey.empty() && (_seenIdempotencyKeys.contains(entry.idempotencyKey) ||
                                                  _unflushedIdempotencyKeys.contains(entry.idempotencyKey))) {
                return;  // already recorded; a re-relayed duplicate is a safe no-op
            }
            entry.seq = ++_nextSeq;
            auto line = toJson(entry);
            line.push_back('\n');
            long long const offsetBeforeWrite = ::morph::core::wideFtell(_file);
            if (_io.fwrite(line.data(), line.size(), _file) != line.size()) {
                // Only this record is rolled back: the ones before it are still
                // buffered, and the next flush() decides their fate.
                rollBackAndThrow(offsetBeforeWrite, "append: short write to");
            }
            if (!entry.idempotencyKey.empty()) {
                _unflushedIdempotencyKeys.insert(std::move(entry.idempotencyKey));
            }
        }

        /// Keeps the first failure of a posted append, for the next `flush()`.
        void notePostedFailure(std::string_view what) {
            notePendingFailure("an append posted from another thread was not written: " + std::string{what});
        }

        void flush() {
            requireOpen("flush");
            makeDurableOrRollBack("flush");
            if (!_pendingFailure.empty()) {
                throw std::runtime_error("FileActionLog::flush: " + std::exchange(_pendingFailure, {}));
            }
        }

        [[nodiscard]] std::vector<LogEntry> entries(std::string_view entityKey) const {
            std::ifstream input{_path};
            if (!input && std::filesystem::exists(_path)) {
                // Distinguish "no journal yet" (absent: legitimately empty, and the
                // constructor's dedup rebuild depends on that) from "journal present
                // but unreadable". Returning {} for the second silently empties the
                // idempotencyKey dedup set OutboxRelay relies on, turning
                // at-least-once-plus-dedup into duplicates with no diagnostic.
                throw std::runtime_error("FileActionLog: cannot read " + _path.string());
            }
            std::vector<std::string> lines;
            std::string line;
            while (std::getline(input, line)) {
                if (!line.empty()) {
                    lines.push_back(line);
                }
            }
            std::vector<LogEntry> out;
            for (std::size_t i = 0; i < lines.size(); ++i) {
                // .at() outside the try, not lines[i] inside it: the loop condition
                // already bounds i, so the bounds check cannot fire, but if it ever
                // could its std::out_of_range would be swallowed by the catch below
                // and mis-reported as a malformed journal line.
                std::string const& rawLine = lines.at(i);
                LogEntry entry;
                try {
                    entry = fromJson(rawLine);
                } catch (const std::exception& exc) {
                    // A crash between `append`'s `fwrite` and the next flush can leave
                    // a truncated final line. Tolerate exactly that — skip a malformed
                    // *trailing* line so the rest of the log stays readable — but a
                    // malformed line mid-file is genuine corruption and is re-thrown.
                    if (i + 1 == lines.size()) {
                        ::morph::log::logWarn("FileActionLog: skipping malformed trailing line in " + _path.string() +
                                              ": " + std::string{exc.what()});
                        break;
                    }
                    throw;
                }
                if (entityKey.empty() || entry.entityKey == entityKey) {
                    out.push_back(std::move(entry));
                }
            }
            return out;
        }

        void rotate(const std::filesystem::path& sealedPath) {
            requireOpen("rotate");
            // Same durability steps as flush(), without its pending-failure
            // report: a failure is raised before the file is closed and
            // renamed, so a segment is never sealed around entries that never
            // reached the disk. The entries it rolls back were appended by
            // whoever flushes next, not by the caller of rotate(), so that flush
            // is told too.
            try {
                makeDurableOrRollBack("rotate");
            } catch (const std::exception& exc) {
                notePendingFailure(std::string{"entries appended before a failed rotate() were not written: "} +
                                   exc.what());
                throw;
            }
            // NOLINTNEXTLINE(cert-err33-c, cppcoreguidelines-owning-memory)
            std::fclose(_file);  // the data is already fsynced above
            _file = nullptr;

            std::error_code renameError;
            std::filesystem::rename(_path, sealedPath, renameError);

            // Reopen the active path regardless of the rename's outcome: on
            // success this creates a fresh empty file; on failure it reopens the
            // same pre-rotation file (still holding every prior entry), so a
            // failed rotation never leaves the log unusable.
            // NOLINTNEXTLINE(cppcoreguidelines-owning-memory) — mirrors std::fopen's own raw-owning-pointer return; closed in the destructor
            _file = _io.fopen(_path.string(), "a");
            ::morph::core::positionAtEnd(_file);

            // Two directory mutations just happened -- the seal rename and, on
            // success, a brand-new active file -- and neither is durable until
            // its directory entry is fsynced. Run regardless of what
            // failed above, so a rotation that is about to throw still leaves
            // whatever succeeded as durable as it can be made; the failure is
            // surfaced below rather than swallowed, same as the pre-rotation
            // fsync above.
            // `unsupported` is not a failure here either -- same reasoning as the
            // constructor's own directory fsync -- but it is not silent either:
            // the contract is that it warns, so an operator knows the rotated
            // names are only as durable as the filesystem makes them. Collapsing
            // the tri-state to a bool here would drop that warning on the floor for
            // both directories, leaving `rotate()` quieter than the construction
            // path that documents the same classification.
            auto const classifyAndWarn = [this](const std::filesystem::path& dir) {
                auto const outcome = ::morph::core::classifyDirectorySync(_io.syncPath(dir));
                if (outcome == ::morph::core::DirectorySync::unsupported) {
                    ::morph::log::logWarn(
                        "FileActionLog::rotate: cannot fsync the directory {}; the log's contents are still fsynced, "
                        "but the rotated directory entries are only as durable as this filesystem makes them",
                        dir.string());
                }
                return outcome;
            };
            bool const dirSyncFailed = classifyAndWarn(_path.parent_path()) == ::morph::core::DirectorySync::failed;
            bool const sealedDirSyncFailed =
                sealedPath.parent_path() != _path.parent_path() &&
                classifyAndWarn(sealedPath.parent_path()) == ::morph::core::DirectorySync::failed;

            if (_file == nullptr) {
                throw std::runtime_error("FileActionLog::rotate: failed to reopen " + _path.string() + " after " +
                                         (renameError ? "a failed" : "a successful") + " rename to " +
                                         sealedPath.string());
            }
            _durableEnd = ::morph::core::wideFtell(_file);
            if (renameError) {
                throw std::runtime_error("FileActionLog::rotate: failed to rename " + _path.string() + " to " +
                                         sealedPath.string() + ": " + renameError.message());
            }
            if (dirSyncFailed || sealedDirSyncFailed) {
                throw std::runtime_error("FileActionLog::rotate: failed to fsync the directory after rotating " +
                                         _path.string() + " to " + sealedPath.string());
            }
        }

    private:
        /// Flushes and fsyncs, then promotes the keys written since the last
        /// success into the durable dedup set. On failure it rolls the file back
        /// to where the last success left it, forgets those keys so their rows
        /// stay retryable, and throws.
        ///
        /// The roll-back is what keeps the file ending on a record boundary. A
        /// record's `fwrite` is a copy into the stdio buffer, so a full disk
        /// shows up here, possibly with part of a record already written; left
        /// in place, the next record would be written straight after those
        /// bytes and merge with them into one unreadable line. Rolling back to
        /// the last durable offset is right whether the runtime discarded the
        /// rest of its buffer or kept it, because either way nothing after that
        /// offset was confirmed to anyone.
        void makeDurableOrRollBack(std::string_view operation) {
            if (_io.fflush(_file) != 0) {
                _unflushedIdempotencyKeys.clear();
                rollBackAndThrow(_durableEnd, std::string{operation} + ": failed to flush");
            }
            if (_io.fsync(_file) != 0) {
                _unflushedIdempotencyKeys.clear();
                rollBackAndThrow(_durableEnd, std::string{operation} + ": failed to fsync");
            }
            _durableEnd = ::morph::core::wideFtell(_file);
            for (const auto& key : _unflushedIdempotencyKeys) {
                _seenIdempotencyKeys.insert(key);
            }
            _unflushedIdempotencyKeys.clear();
        }

        /// Truncates the file back to @p offset after a failed write, flush or
        /// fsync, then throws. "a" mode means any partial bytes would sit exactly
        /// where the next append resumes. See `rollBackShortWrite()` for why it
        /// flushes before truncating and resyncs `_file`'s stdio position.
        ///
        /// When the truncation cannot be done, partial bytes may remain at the
        /// end of the file. `repairTornTail()` heals that at the next
        /// construction, but only while it is still the *trailing* line: one more
        /// append on this handle would concatenate onto it and move the damage to
        /// an interior position, which nothing heals. So every later append is
        /// refused until the log is reopened.
        [[noreturn]] void rollBackAndThrow(long long offset, const std::string& what) {
            if (::morph::core::rollBackShortWrite(_io, _file, _path, offset) == ::morph::core::RollBack::torn) {
                _tornTail = true;
            }
            throw std::runtime_error("FileActionLog::" + what + " " + _path.string());
        }

        /// Keeps the first failure the next `flush()` must report.
        void notePendingFailure(std::string what) {
            if (_pendingFailure.empty()) {
                _pendingFailure = std::move(what);
            }
        }

        /// Throws if no file handle is open. Reachable only after a `rotate()` whose
        /// reopen failed: that path deliberately leaves `_file` null rather than
        /// dangling, so every entry point has to say so instead of dereferencing it.
        void requireOpen(std::string_view what) const {
            if (_file == nullptr) {
                throw std::runtime_error("FileActionLog::" + std::string{what} + ": " + _path.string() +
                                         " is not open (a previous rotate() failed to reopen it)");
            }
        }

        std::filesystem::path _path;
        ::morph::core::FileIoOps _io;
        std::FILE* _file = nullptr;
        // Set when a failed write could not be rolled back, so a partial record may
        // still sit at the end of `_path`. Every later append is refused, which is
        // what keeps that partial record the trailing line -- the only position
        // `repairTornTail()` can heal it from at the next construction.
        bool _tornTail = false;
        /// File offset at which the last successful flush (or the open) left
        /// the file: everything before it is durable, nothing after it was
        /// confirmed. A failed flush rolls back to here.
        long long _durableEnd = -1;
        uint64_t _nextSeq{0};
        /// Keys confirmed durable by a successful `flush()`.
        std::unordered_set<std::string> _seenIdempotencyKeys;
        /// Keys written since the last successful `flush()`. Promoted into
        /// `_seenIdempotencyKeys` on success, discarded on failure so the
        /// corresponding rows stay retryable.
        std::unordered_set<std::string> _unflushedIdempotencyKeys;
        /// The first failure since the last `flush()` that the next `flush()`
        /// must report: a posted append that failed, or entries a failed
        /// `rotate()` rolled back.
        std::string _pendingFailure;
    };

    ::morph::exec::detail::OwnedState<State> _owned;
};

}  // namespace morph::journal
