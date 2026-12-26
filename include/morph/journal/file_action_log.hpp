// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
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
#include "../util/json_write.hpp"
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
/// @par Dedup horizon
/// A key is deduplicated from its append through the first `rotate()` after
/// it, and not past the second (`kDedupHorizonRotations`). `rotate()` keeps the
/// keys of the segment it seals in a carried-keys file beside the active one
/// (`carriedKeysPath()`), so a reopen rebuilds the same set without knowing
/// where the host put the sealed segments.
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

    /// @brief How many `rotate()` calls an idempotency key outlives.
    ///
    /// A key is deduplicated while its entry is in the active file and after the
    /// `rotate()` that seals that entry; the next `rotate()` forgets it, and a
    /// duplicate appended after that one is written.
    static constexpr int kDedupHorizonRotations = 1;

    /// @brief The file in which `rotate()` keeps the keys of the segment it sealed.
    /// @param path The active file's path.
    /// @return @p path with `.keys` appended.
    [[nodiscard]] static std::filesystem::path carriedKeysPath(const std::filesystem::path& path) {
        auto carried = path;
        carried += ".keys";
        return carried;
    }

    /// @brief Opens (creating if necessary) @p path for appending, owned by @p owner.
    ///
    /// Also rebuilds the `idempotencyKey` dedup set (see `append()`) from
    /// whatever is already on disk at @p path — an O(n) scan of the existing
    /// file's contents, paid once here, not on every `append()` — plus the
    /// keys the last `rotate()` carried forward (`carriedKeysPath()`). Runs on
    /// the constructing thread, before anything else can reach the log.
    /// @param owner The executor every access runs on; must run one task at a
    ///        time. Borrowed: it must outlive this log and run what it posts.
    /// @param path File to append entries to.
    /// @param ioOps Injectable file-I/O primitives; defaults to the real
    ///        syscalls. Test-only seam — see `morph::core::FileIoOps`'s own
    ///        docs — for forcing the failure branches that need a real
    ///        OS-level I/O error to reach.
    /// @throws std::runtime_error if the file, or an existing carried-keys file, cannot be opened.
    /// @throws SerializationError if an existing file at @p path has a malformed
    ///         *interior* line (a malformed trailing line is tolerated — see
    ///         `entries()`), or if the carried-keys file is not a JSON array of
    ///         strings.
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
    /// @par Dedup across a rotation
    /// Before the rename, the idempotency keys of the segment being sealed
    /// replace the carried-keys file (`carriedKeysPath()`), written beside it,
    /// fsynced and renamed over it. Keys carried by the previous rotation are
    /// dropped: see `kDedupHorizonRotations`.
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
    ///         `flush()` does, and the next `flush()` reports them); if the
    ///         carried-keys file cannot be written (also before anything is
    ///         closed or renamed: the log is left unrotated, with its dedup set
    ///         and the previous carried-keys file unchanged); if renaming
    ///         to @p sealedPath fails — in that case the *original* active file
    ///         is reopened in place (still holding every entry recorded before
    ///         the call, so no data is lost; the rotation simply did not
    ///         happen) and the previous carried keys are written back — or if reopening the active path afterward
    ///         fails outright (only possible if the rename itself succeeded and the original path's directory then
    ///         became unwritable). After that last case the log has no open file: `append()`, `flush()`, and a further
    ///         `rotate()` all throw with that diagnosis rather than dereferencing a null handle, and destruction is
    ///         still safe.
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
            _carriedIdempotencyKeys = readCarriedKeys();
            _file = _io.fopen(::morph::core::utf8Path(_path), "a");
            ::morph::core::positionAtEnd(_file);
            if (_file == nullptr) {
                throw std::runtime_error("FileActionLog: failed to open " + ::morph::core::utf8Path(_path));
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
                throw std::runtime_error("FileActionLog: failed to fsync directory after creating " +
                                         ::morph::core::utf8Path(_path));
            }
            if (dirSync == ::morph::core::DirectorySync::unsupported) {
                ::morph::log::logWarn(
                    "FileActionLog: cannot fsync the directory containing {}; the log's contents are still fsynced, "
                    "but its directory entry is only as durable as this filesystem makes it",
                    ::morph::core::utf8Path(_path));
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
                throw std::runtime_error("FileActionLog::append: refusing to append to " +
                                         ::morph::core::utf8Path(_path) +
                                         " after a failed write that could not be rolled back; reopen the log to "
                                         "have it repaired");
            }
            if (!entry.idempotencyKey.empty() && (_seenIdempotencyKeys.contains(entry.idempotencyKey) ||
                                                  _unflushedIdempotencyKeys.contains(entry.idempotencyKey) ||
                                                  _carriedIdempotencyKeys.contains(entry.idempotencyKey))) {
                return;  // already recorded; a re-relayed duplicate is a safe no-op
            }
            entry.seq = ++_nextSeq;
            auto line = toJson(entry);
            line.push_back('\n');
            if (_io.fwrite(line.data(), line.size(), _file) != line.size()) {
                // The runtime may have dropped the whole buffer with the write that failed, the records before this
                // one included, so they are rolled back with it. Their appends returned normally: the next flush()
                // reports the loss.
                if (_unflushedEntries) {
                    notePendingFailure("entries appended before a failed append() were not written");
                }
                forgetUnflushed();
                rollBackAndThrow(_durableEnd, "append: short write to");
            }
            _unflushedEntries = true;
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
            // Binary, so no byte reads as the end of the file (a text-mode read on Windows stops at 0x1A); the
            // '\r' a text-mode write puts before each '\n' is dropped from the line below.
            std::error_code sizeError;
            auto const fileSize = std::filesystem::file_size(_path, sizeError);
            std::ifstream input{_path, std::ios::binary};
            if (!input && std::filesystem::exists(_path)) {
                // Distinguish "no journal yet" (absent: legitimately empty, and the
                // constructor's dedup rebuild depends on that) from "journal present
                // but unreadable". Returning {} for the second silently empties the
                // idempotencyKey dedup set OutboxRelay relies on, turning
                // at-least-once-plus-dedup into duplicates with no diagnostic.
                throw std::runtime_error("FileActionLog: cannot read " + ::morph::core::utf8Path(_path));
            }
            std::vector<std::string> lines;
            std::string line;
            std::uintmax_t consumed = 0;
            while (std::getline(input, line)) {
                consumed += line.size() + 1;
                if (!line.empty() && line.back() == '\r') {
                    line.pop_back();
                }
                if (!line.empty()) {
                    lines.push_back(line);
                }
            }
            // A read error ends the loop as the end of the file does. Taking the part read for the whole journal
            // would drop the later entries' idempotency keys, and a relayed entry could be written twice. The last
            // line may lack its '\n', which counts one byte more than the file holds.
            if (input.bad() || (!sizeError && consumed < fileSize)) {
                throw std::runtime_error("FileActionLog: reading " + ::morph::core::utf8Path(_path) +
                                         " stopped before its end");
            }
            // The last line ends in its '\n' when every byte read was counted once.
            bool const lastLineComplete = !sizeError && consumed == fileSize;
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
                    // trailing line without its '\n' so the rest of the log stays
                    // readable. A complete line that does not decode is not a torn
                    // write, wherever it is: tolerating it as the last line would let
                    // the next append push it inside, after which no read succeeds.
                    if (i + 1 == lines.size() && !lastLineComplete) {
                        ::morph::log::logWarn("FileActionLog: skipping malformed trailing line in " +
                                              ::morph::core::utf8Path(_path) + ": " + std::string{exc.what()});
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
            // Before the rename, so a crash between the two leaves the sealed
            // segment's keys carried rather than lost. A failure here leaves the
            // log unrotated.
            writeCarriedKeys(_seenIdempotencyKeys);
            // NOLINTNEXTLINE(cert-err33-c, cppcoreguidelines-owning-memory)
            std::fclose(_file);  // the data is already fsynced above
            _file = nullptr;

            std::error_code renameError;
            std::filesystem::rename(_path, sealedPath, renameError);
            if (renameError) {
                // The rotation did not happen, so the keys carried before it still are.
                try {
                    writeCarriedKeys(_carriedIdempotencyKeys);
                } catch (const std::exception& exc) {
                    ::morph::log::logError("FileActionLog::rotate: {}", exc.what());
                }
            } else {
                _carriedIdempotencyKeys = std::exchange(_seenIdempotencyKeys, {});
            }

            // Reopen the active path regardless of the rename's outcome: on
            // success this creates a fresh empty file; on failure it reopens the
            // same pre-rotation file (still holding every prior entry), so a
            // failed rotation never leaves the log unusable.
            // NOLINTNEXTLINE(cppcoreguidelines-owning-memory) — mirrors std::fopen's own raw-owning-pointer return; closed in the destructor
            _file = _io.fopen(::morph::core::utf8Path(_path), "a");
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
                        ::morph::core::utf8Path(dir));
                }
                return outcome;
            };
            bool const dirSyncFailed = classifyAndWarn(_path.parent_path()) == ::morph::core::DirectorySync::failed;
            bool const sealedDirSyncFailed =
                sealedPath.parent_path() != _path.parent_path() &&
                classifyAndWarn(sealedPath.parent_path()) == ::morph::core::DirectorySync::failed;

            if (_file == nullptr) {
                throw std::runtime_error("FileActionLog::rotate: failed to reopen " + ::morph::core::utf8Path(_path) +
                                         " after " + (renameError ? "a failed" : "a successful") + " rename to " +
                                         ::morph::core::utf8Path(sealedPath));
            }
            _durableEnd = ::morph::core::wideFtell(_file);
            if (renameError) {
                throw std::runtime_error("FileActionLog::rotate: failed to rename " + ::morph::core::utf8Path(_path) +
                                         " to " + ::morph::core::utf8Path(sealedPath) + ": " + renameError.message());
            }
            if (dirSyncFailed || sealedDirSyncFailed) {
                throw std::runtime_error("FileActionLog::rotate: failed to fsync the directory after rotating " +
                                         ::morph::core::utf8Path(_path) + " to " +
                                         ::morph::core::utf8Path(sealedPath));
            }
        }

    private:
        [[nodiscard]] std::filesystem::path carriedKeysFile() const { return carriedKeysPath(_path); }

        /// The keys the last `rotate()` carried forward; empty when there is no carried-keys file.
        [[nodiscard]] std::unordered_set<std::string> readCarriedKeys() const {
            auto const file = carriedKeysFile();
            // The throwing overload: a path whose existence cannot be determined refuses the open
            // (std::filesystem::filesystem_error) rather than reading as "no keys carried".
            if (!std::filesystem::exists(file)) {
                return {};
            }
            if (!_io.canOpenForRead(file)) {
                throw std::runtime_error("FileActionLog: cannot read " + ::morph::core::utf8Path(file));
            }
            std::ifstream input{file, std::ios::binary};
            // A read that stops short leaves text without its closing bracket, which the parse below refuses.
            std::string text{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
            std::vector<std::string> keys;
            static constexpr glz::opts kStrict{.null_terminated = false};
            if (auto const error = glz::read<kStrict>(keys, text); error) {
                throw SerializationError{"FileActionLog: " + ::morph::core::utf8Path(file) +
                                         " is not a JSON array of keys: " + glz::format_error(error, text)};
            }
            return {std::make_move_iterator(keys.begin()), std::make_move_iterator(keys.end())};
        }

        /// Replaces the carried-keys file with @p keys: written beside it, fsynced, then renamed over it, so a
        /// crash leaves either the old file or the new one. No keys removes the file.
        void writeCarriedKeys(const std::unordered_set<std::string>& keys) {
            auto const file = carriedKeysFile();
            std::error_code fileError;
            if (keys.empty()) {
                std::filesystem::remove(file, fileError);
                if (fileError) {
                    throw std::runtime_error("FileActionLog::rotate: failed to remove " +
                                             ::morph::core::utf8Path(file) + ": " + fileError.message());
                }
                return;
            }
            std::vector<std::string> sorted{keys.begin(), keys.end()};
            std::ranges::sort(sorted);
            // An array of strings always encodes, so value() cannot throw here.
            auto const text = ::morph::json::write(sorted).value();
            auto staged = file;
            staged += ".tmp";
            bool written = false;
            // NOLINTNEXTLINE(cppcoreguidelines-owning-memory) — closed below
            if (std::FILE* const handle = _io.fopen(::morph::core::utf8Path(staged), "wb"); handle != nullptr) {
                written = _io.fwrite(text.data(), text.size(), handle) == text.size() && _io.fflush(handle) == 0 &&
                          _io.fsync(handle) == 0;
                // Its result is not needed: the fsync above has already either made the bytes durable or reported
                // that it could not, and closing cannot change which.
                // NOLINTNEXTLINE(cert-err33-c, cppcoreguidelines-owning-memory)
                std::fclose(handle);
            }
            if (written) {
                std::filesystem::rename(staged, file, fileError);
            }
            if (!written || fileError) {
                std::error_code ignored;
                std::filesystem::remove(staged, ignored);
                throw std::runtime_error("FileActionLog::rotate: failed to write the carried idempotency keys to " +
                                         ::morph::core::utf8Path(file));
            }
        }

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
                forgetUnflushed();
                rollBackAndThrow(_durableEnd, std::string{operation} + ": failed to flush");
            }
            if (_io.fsync(_file) != 0) {
                forgetUnflushed();
                rollBackAndThrow(_durableEnd, std::string{operation} + ": failed to fsync");
            }
            _durableEnd = ::morph::core::wideFtell(_file);
            for (const auto& key : _unflushedIdempotencyKeys) {
                _seenIdempotencyKeys.insert(key);
            }
            forgetUnflushed();
        }

        /// Forgets what was appended since the last successful `flush()`: it is durable now, or it was rolled back.
        void forgetUnflushed() noexcept {
            _unflushedIdempotencyKeys.clear();
            _unflushedEntries = false;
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
            throw std::runtime_error("FileActionLog::" + what + " " + ::morph::core::utf8Path(_path));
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
                throw std::runtime_error("FileActionLog::" + std::string{what} + ": " +
                                         ::morph::core::utf8Path(_path) +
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
        /// Keys of the active file's entries, confirmed durable by a successful `flush()`.
        std::unordered_set<std::string> _seenIdempotencyKeys;
        /// Keys of the segment the last `rotate()` sealed, as in the carried-keys file.
        std::unordered_set<std::string> _carriedIdempotencyKeys;
        /// Keys written since the last successful `flush()`. Promoted into
        /// `_seenIdempotencyKeys` on success, discarded on failure so the
        /// corresponding rows stay retryable.
        std::unordered_set<std::string> _unflushedIdempotencyKeys;
        /// Whether an entry, with a key or without, was appended since the last successful `flush()`.
        bool _unflushedEntries = false;
        /// The first failure since the last `flush()` that the next `flush()` must report: a posted append that
        /// failed, or entries a failed `append()` or `rotate()` rolled back.
        std::string _pendingFailure;
    };

    ::morph::exec::detail::OwnedState<State> _owned;
};

}  // namespace morph::journal
