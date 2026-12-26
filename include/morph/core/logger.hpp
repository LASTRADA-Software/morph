// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <morph/export.hpp>
#include <mutex>
#include <print>
#include <string>
#include <string_view>

namespace morph::log {

/// @brief Severity levels for the logging system.
enum class LogLevel : std::uint8_t {
    /// @brief Fine-grained diagnostic output.
    debug = 0,
    /// @brief General informational messages.
    info = 1,
    /// @brief Recoverable conditions worth noting.
    warn = 2,
    /// @brief Errors that should be investigated.
    error = 3,
    /// @brief Suppresses all output when used as the minimum level.
    off = 4,
};

/// @brief What a log site knows about a record beyond its text.
///
/// Holds views: what they name must outlive the logging call. Every field is
/// empty by default.
struct LogFields {
    /// @brief The subsystem writing the record, such as `remote.error`.
    std::string_view category;
    /// @brief The call's `Context::requestId`; empty when the record is not about a call.
    std::string_view requestId;
    /// @brief The call's model type; empty when the record is not about a call.
    std::string_view modelType;
    /// @brief The call's action type; empty when the record is not about a call.
    std::string_view actionType;
};

/// @brief One log record, as a sink installed with `setRecordSink` receives it.
///
/// Every view is valid only for the duration of the sink call.
struct LogRecord {
    /// @brief The record's level.
    LogLevel level{LogLevel::debug};
    /// @brief When the record passed the level filter, read before the sink lock is taken.
    std::chrono::system_clock::time_point time;
    /// @brief The subsystem that wrote it; empty for a record written without `LogFields`.
    std::string_view category;
    /// @brief The text as written. A `setLogger` sink receives it escaped, which
    ///        for text with no control byte is the same bytes.
    std::string_view message;
    /// @brief The call's `Context::requestId`, bounded by `kMaxLogFieldBytes`; empty when the record is not about a
    ///        call or the call has none.
    std::string_view requestId;
    /// @brief The call's model type; empty when the record is not about a call or its envelope names none.
    std::string_view modelType;
    /// @brief The call's action type; empty when the record is not about a call or its envelope names none.
    std::string_view actionType;
};

/// @brief Longest call field (`requestId`, `modelType`, `actionType`) a record
///        carries whole, in bytes, inclusive.
///
/// A longer field reaches the sink as its first `kMaxLogFieldBytes` bytes
/// followed by `...`. The fields come from the client, so without a bound one
/// envelope could hand every sink a value as long as the envelope cap.
inline constexpr std::size_t kMaxLogFieldBytes = 256;

/// @brief Sink type for structured records. Installed with `setRecordSink`.
using RecordSink = std::function<void(const LogRecord&)>;

namespace detail {

/// @brief Returns the human-readable name for a log level.
constexpr std::string_view levelName(LogLevel level) noexcept {
    switch (level) {
        case LogLevel::debug:
            return "DEBUG";
        case LogLevel::info:
            return "INFO ";
        case LogLevel::warn:
            return "WARN ";
        case LogLevel::error:
            return "ERROR";
        case LogLevel::off:
            return "OFF  ";
        default:
            return "?    ";
    }
}

/// @brief Text sink function type, what `setLogger` takes.
using Logger = std::function<void(LogLevel, std::string_view)>;

/// @brief Whether @p msg holds no control byte (`< 0x20`, or `0x7f` DEL), so a
///        text sink can be handed it as it is.
/// @param msg The text to check.
/// @return `true` when `sanitizeLogLine(msg)` would return the same bytes.
[[nodiscard]] constexpr bool isCleanLogLine(std::string_view msg) noexcept {
    return std::ranges::none_of(msg, [](char const chr) {
        auto const byte = static_cast<unsigned char>(chr);
        return byte < 0x20 || byte == 0x7f;
    });
}

/// @brief Escapes newline and control characters so a message cannot forge log
///        lines (log injection).
///
/// A message is a single logical record; a text sink emits it as one line.
/// User-controlled text containing \n, \r, or other C0 control bytes could
/// otherwise splice a forged `[ERROR] ...` line into the stream or corrupt a
/// line-oriented log parser. This replaces CR/LF/TAB with their C-style escapes
/// (\n, \r, \t) and any remaining control byte (< 0x20, or 0x7f DEL)
/// with a \xHH escape, leaving printable text (including non-ASCII UTF-8
/// continuation bytes `>= 0x80`) untouched. It is a cheap single pass with no
/// per-byte escaping work on the common (clean) path (just one string copy).
/// @param msg Raw message to sanitize.
/// @return @p msg with control characters escaped; the same bytes if already clean.
inline std::string sanitizeLogLine(std::string_view msg) {
    auto needsEscape = [](unsigned char chr) { return chr < 0x20 || chr == 0x7f; };
    std::size_t firstBad = std::string_view::npos;
    for (std::size_t i = 0; i < msg.size(); ++i) {
        if (needsEscape(static_cast<unsigned char>(msg[i]))) {
            firstBad = i;
            break;
        }
    }
    if (firstBad == std::string_view::npos) {
        return std::string{msg};  // clean: one copy, no per-char work
    }
    std::string out;
    out.reserve(msg.size() + 8);
    out.append(msg.substr(0, firstBad));
    static constexpr std::string_view kHex = "0123456789abcdef";
    for (std::size_t i = firstBad; i < msg.size(); ++i) {
        const auto chr = static_cast<unsigned char>(msg[i]);
        switch (chr) {
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (needsEscape(chr)) {
                    out += "\\x";
                    out.push_back(kHex[chr >> 4]);
                    out.push_back(kHex[chr & 0x0f]);
                } else {
                    out.push_back(static_cast<char>(chr));
                }
                break;
        }
    }
    return out;
}

/// @brief The record sink that hands a text sink the level and the message,
///        escaped.
///
/// The one place a text sink's message is escaped, so every text sink gets it:
/// the default one, `setLogger`'s and `ScopedLoggerOverride`'s. A message with
/// no control byte is passed on as the record's own view, with no copy.
/// @param logger A text sink; null gives a null record sink.
/// @return A record sink calling @p logger, or null.
inline RecordSink textSink(Logger logger) {
    if (!logger) {
        return nullptr;
    }
    return [logger = std::move(logger)](const LogRecord& record) {
        if (isCleanLogLine(record.message)) {
            logger(record.level, record.message);
            return;
        }
        std::string const escaped = sanitizeLogLine(record.message);
        logger(record.level, escaped);
    };
}

struct LogState {
    // One sink for both kinds: a text sink is held wrapped by `textSink`, the
    // default one too, so it is escaped where every text sink is.
    RecordSink sink = textSink(
        [](LogLevel level, std::string_view message) { std::println(stderr, "[{}] {}", levelName(level), message); });
    // Atomic so the level check is a lock-free fast path: `logFormat` and `log`
    // can reject a suppressed message without touching `mtx` or formatting it.
    //
    // `warn`, not `debug`: linking morph must not hand the framework a
    // consumer's stderr. At `debug` every dispatch is traced, so any
    // application linking morph would inherit that output without asking for
    // it. Deliberately one value in every build configuration rather than
    // keying on NDEBUG: this is a default member initializer in a header, so a
    // config-dependent one gives translation units compiled with different
    // settings two definitions of `LogState` and of the inline `logState()`,
    // which is an ODR violation the linker resolves silently and arbitrarily.
    // `setLogLevel(LogLevel::debug)` is the one line that turns it all back on.
    std::atomic<LogLevel> minLevel{LogLevel::warn};
    std::mutex mtx;  // guards `sink` (and serialises sink invocation)
    // Records discarded because the sink, the lock, or formatting threw. The
    // logging layer is noexcept, so a failure cannot be reported by
    // propagating; this counter is what keeps it from being silent.
    std::atomic<std::uint64_t> dropped{0};
};

MORPH_API LogState& logState();

/// @brief @p field, or its first `kMaxLogFieldBytes` bytes and `...` when it is longer.
/// @param field   A call field.
/// @param storage Holds the truncated copy; untouched when @p field fits.
/// @return A view of @p field or of @p storage.
inline std::string_view boundedField(std::string_view field, std::string& storage) {
    if (field.size() <= kMaxLogFieldBytes) {
        return field;
    }
    storage.reserve(kMaxLogFieldBytes + 3);
    storage.assign(field.substr(0, kMaxLogFieldBytes));
    storage.append("...");
    return storage;
}

/// @brief Internal emit entry point used by the public level helpers.
///
/// The sink is invoked while `mtx` is held, so sink calls are serialised. A sink
/// must therefore not call back into `morph::log` (log, `setLogger`, or
/// construct a `ScopedLoggerOverride`) — `std::mutex` is non-recursive and that
/// would self-deadlock — and should not block for long.
/// @param level  The record's level.
/// @param fields The record's category and call fields.
/// @param msg    The text.
inline void log(LogLevel level, const LogFields& fields, std::string_view msg) noexcept {
    auto& state = logState();
    if (level < state.minLevel.load(std::memory_order_relaxed)) {
        return;  // lock-free reject of suppressed messages
    }
    // Nothing here may escape. Emitting a log record must never be able to
    // disrupt the code that asked for it -- least of all a destructor, where
    // an escaping exception is `std::terminate`. Three things inside can
    // throw: `std::mutex::lock` (`std::system_error`), the sink itself, and
    // any allocation the sink performs (the default one builds a sanitised
    // copy). All three are the logging layer's problem, not the caller's.
    try {
        // Call fields are the client's text: bounded here, where every record is built.
        std::string requestId;
        std::string modelType;
        std::string actionType;
        // Read before the lock, so waiting for it does not move the record's time.
        LogRecord const record{.level = level,
                               .time = std::chrono::system_clock::now(),
                               .category = fields.category,
                               .message = msg,
                               .requestId = boundedField(fields.requestId, requestId),
                               .modelType = boundedField(fields.modelType, modelType),
                               .actionType = boundedField(fields.actionType, actionType)};
        std::scoped_lock const lock{state.mtx};
        if (state.sink) {
            state.sink(record);
        }
    } catch (...) {
        state.dropped.fetch_add(1, std::memory_order_relaxed);
    }
}

/// @brief `log` for a record written without fields.
/// @param level The record's level.
/// @param msg   The text.
inline void log(LogLevel level, std::string_view msg) noexcept { log(level, LogFields{}, msg); }

}  // namespace detail

// ── Configuration ─────────────────────────────────────────────────────────────

/// @brief Replaces the global log sink.
///
/// Thread-safe. The new sink is called for every message whose level meets the
/// current minimum, with the message's control bytes escaped (see
/// `detail::sanitizeLogLine`). Pass a no-op lambda to silence all output.
/// @param logger New sink function.
inline void setLogger(std::function<void(LogLevel, std::string_view)> logger) {
    // Wrapped outside the lock: it allocates.
    auto sink = detail::textSink(std::move(logger));
    // Swapped, so the replaced sink is destroyed after the lock is released: its destructor may log.
    std::scoped_lock const lock{detail::logState().mtx};
    detail::logState().sink.swap(sink);
}

/// @brief Replaces the global log sink with one that receives structured records.
///
/// Thread-safe. Replaces a sink installed with `setLogger` too: there is one
/// sink. It is called as a `setLogger` sink is, under the same lock, with the
/// record's text as written: a record sink is not escaped.
/// @param sink New sink, or null to silence all output.
inline void setRecordSink(RecordSink sink) {
    // Swapped, so the replaced sink is destroyed after the lock is released: its destructor may log.
    std::scoped_lock const lock{detail::logState().mtx};
    detail::logState().sink.swap(sink);
}

/// @brief Sets the minimum log level.
///
/// Messages below this level are silently dropped. Thread-safe.
/// @param level Minimum level to emit.
inline void setLogLevel(LogLevel level) { detail::logState().minLevel.store(level, std::memory_order_relaxed); }

/// @brief Returns the current minimum log level. Thread-safe.
/// @return The active minimum level.
inline LogLevel getLogLevel() { return detail::logState().minLevel.load(std::memory_order_relaxed); }

/// @brief Number of log records discarded because emitting them threw.
///
/// The logging helpers are `noexcept`, so a sink that throws, a lock
/// acquisition that fails, or a formatting error cannot be reported by
/// propagating to the caller. Each such record increments this counter
/// instead, so the failure is observable rather than silent. It counts
/// *failures*, not level-suppressed messages: a message below the minimum
/// level is not a dropped record.
///
/// Monotonic for the life of the process, and never reset. Compare two reads
/// to attribute drops to a region of code. Thread-safe.
///
/// @return The total number of records dropped since process start.
[[nodiscard]] inline std::uint64_t droppedLogRecords() noexcept {
    return detail::logState().dropped.load(std::memory_order_relaxed);
}

// ── Level helpers ─────────────────────────────────────────────────────────────

namespace detail {

/// @brief Formats @p fmt with @p args and forwards to `log()`.
///
/// The level is checked *before* formatting, so a suppressed call pays no
/// `std::format` / allocation cost.
/// @tparam Args The format arguments' types.
/// @param level  The record's level.
/// @param fields The record's category and call fields.
/// @param fmt    The format string.
/// @param args   The format arguments.
template <typename... Args>
void logFormat(LogLevel level, const LogFields& fields, std::format_string<Args...> fmt, Args&&... args) noexcept {
    if (level < logState().minLevel.load(std::memory_order_relaxed)) {
        return;
    }
    // `std::format` allocates, so it can throw `std::bad_alloc`, and a user
    // type's `formatter` may throw anything at all. `log()` guards its own
    // body but cannot guard its argument, so the call is wrapped here.
    try {
        log(level, fields, std::format(fmt, std::forward<Args>(args)...));
    } catch (...) {
        logState().dropped.fetch_add(1, std::memory_order_relaxed);
    }
}

/// @brief `logFormat` for a record written without fields.
/// @tparam Args The format arguments' types.
/// @param level The record's level.
/// @param fmt   The format string.
/// @param args  The format arguments.
template <typename... Args>
void logFormat(LogLevel level, std::format_string<Args...> fmt, Args&&... args) noexcept {
    logFormat(level, LogFields{}, fmt, std::forward<Args>(args)...);
}

}  // namespace detail

/// @brief Logs @p msg at `LogLevel::debug`.
inline void logDebug(std::string_view msg) noexcept { detail::log(LogLevel::debug, msg); }
/// @brief Logs @p msg at `LogLevel::info`.
inline void logInfo(std::string_view msg) noexcept { detail::log(LogLevel::info, msg); }
/// @brief Logs @p msg at `LogLevel::warn`.
inline void logWarn(std::string_view msg) noexcept { detail::log(LogLevel::warn, msg); }
/// @brief Logs @p msg at `LogLevel::error`.
inline void logError(std::string_view msg) noexcept { detail::log(LogLevel::error, msg); }

/// @brief Logs a formatted message at `LogLevel::debug`.
template <typename... Args>
void logDebug(std::format_string<Args...> fmt, Args&&... args) noexcept {
    detail::logFormat(LogLevel::debug, fmt, std::forward<Args>(args)...);
}
/// @brief Logs a formatted message at `LogLevel::info`.
template <typename... Args>
void logInfo(std::format_string<Args...> fmt, Args&&... args) noexcept {
    detail::logFormat(LogLevel::info, fmt, std::forward<Args>(args)...);
}
/// @brief Logs a formatted message at `LogLevel::warn`.
template <typename... Args>
void logWarn(std::format_string<Args...> fmt, Args&&... args) noexcept {
    detail::logFormat(LogLevel::warn, fmt, std::forward<Args>(args)...);
}
/// @brief Logs a formatted message at `LogLevel::error`.
template <typename... Args>
void logError(std::format_string<Args...> fmt, Args&&... args) noexcept {
    detail::logFormat(LogLevel::error, fmt, std::forward<Args>(args)...);
}

/// @brief Logs a formatted message at `LogLevel::debug`, with the record's fields.
/// @tparam Args The format arguments' types.
/// @param fields The record's category and call fields.
/// @param fmt    The format string.
/// @param args   The format arguments.
template <typename... Args>
void logDebug(const LogFields& fields, std::format_string<Args...> fmt, Args&&... args) noexcept {
    detail::logFormat(LogLevel::debug, fields, fmt, std::forward<Args>(args)...);
}
/// @brief Logs a formatted message at `LogLevel::info`, with the record's fields.
/// @tparam Args The format arguments' types.
/// @param fields The record's category and call fields.
/// @param fmt    The format string.
/// @param args   The format arguments.
template <typename... Args>
void logInfo(const LogFields& fields, std::format_string<Args...> fmt, Args&&... args) noexcept {
    detail::logFormat(LogLevel::info, fields, fmt, std::forward<Args>(args)...);
}
/// @brief Logs a formatted message at `LogLevel::warn`, with the record's fields.
/// @tparam Args The format arguments' types.
/// @param fields The record's category and call fields.
/// @param fmt    The format string.
/// @param args   The format arguments.
template <typename... Args>
void logWarn(const LogFields& fields, std::format_string<Args...> fmt, Args&&... args) noexcept {
    detail::logFormat(LogLevel::warn, fields, fmt, std::forward<Args>(args)...);
}
/// @brief Logs a formatted message at `LogLevel::error`, with the record's fields.
/// @tparam Args The format arguments' types.
/// @param fields The record's category and call fields.
/// @param fmt    The format string.
/// @param args   The format arguments.
template <typename... Args>
void logError(const LogFields& fields, std::format_string<Args...> fmt, Args&&... args) noexcept {
    detail::logFormat(LogLevel::error, fields, fmt, std::forward<Args>(args)...);
}

// ── Scoped override (test fixture) ────────────────────────────────────────────

/// @brief RAII helper that swaps the global logger and level for the lifetime
///        of the object, and restores them in the destructor.
///
/// Designed for tests that want to capture log output without leaking the
/// custom sink into other tests. Thread-safe construction and destruction —
/// the global mutex is acquired briefly during each.
///
/// @code
/// {
///     std::vector<std::string> captured;
///     morph::log::ScopedLoggerOverride guard{
///         [&](morph::log::LogLevel, std::string_view msg) { captured.emplace_back(msg); },
///         morph::log::LogLevel::debug,
///     };
///     // ... run code that logs ...
/// }  // previous sink + level restored here
/// @endcode
class ScopedLoggerOverride {
public:
    /// @brief Snapshots the current sink + level so they can be restored.
    ///
    /// Use this when test code will install its own sink mid-test via
    /// `setLogger()` / `setLogLevel()` and just wants automatic restoration.
    ScopedLoggerOverride() {
        // NOLINTBEGIN(cppcoreguidelines-prefer-member-initializer) — these must be
        // read while holding the lock, and a member-initializer list would read
        // the global state before the mutex is acquired. For `sink` (a
        // std::function) that would be a genuine data race; `minLevel` is a
        // std::atomic and would merely be stale. The reason both are taken here
        // is that they must be captured as one *pair*: setLogger and setLogLevel
        // are separate calls, and a snapshot straddling them would restore a
        // combination that never existed.
        std::scoped_lock const lock{detail::logState().mtx};
        _savedSink = detail::logState().sink;
        _savedLevel = detail::logState().minLevel;
        // NOLINTEND(cppcoreguidelines-prefer-member-initializer)
    }

    /// @brief Installs @p sink and @p level; saves whatever was there before.
    ///
    /// @param sink  New logger sink. Pass a no-op lambda to suppress output entirely.
    /// @param level New minimum level. Defaults to `debug` so every message reaches @p sink.
    explicit ScopedLoggerOverride(std::function<void(LogLevel, std::string_view)> sink,
                                  LogLevel level = LogLevel::debug) {
        // NOLINTBEGIN(cppcoreguidelines-prefer-member-initializer) — snapshot and
        // install happen under one lock; a member-initializer list would read the
        // previous state outside the mutex, racing a concurrent setLogger.
        auto wrapped = detail::textSink(std::move(sink));
        std::scoped_lock const lock{detail::logState().mtx};
        _savedSink = std::move(detail::logState().sink);
        _savedLevel = detail::logState().minLevel;
        detail::logState().sink = std::move(wrapped);
        detail::logState().minLevel = level;
        // NOLINTEND(cppcoreguidelines-prefer-member-initializer)
    }

    /// @brief Restores the saved sink and level.
    ~ScopedLoggerOverride() {
        // Swapped, so the replaced sink goes with this object, after the lock is released: its destructor may log.
        std::scoped_lock const lock{detail::logState().mtx};
        detail::logState().sink.swap(_savedSink);
        detail::logState().minLevel = _savedLevel;
    }

    ScopedLoggerOverride(const ScopedLoggerOverride&) = delete;
    ScopedLoggerOverride& operator=(const ScopedLoggerOverride&) = delete;
    ScopedLoggerOverride(ScopedLoggerOverride&&) = delete;
    ScopedLoggerOverride& operator=(ScopedLoggerOverride&&) = delete;

private:
    RecordSink _savedSink;
    LogLevel _savedLevel{LogLevel::debug};
};

}  // namespace morph::log
