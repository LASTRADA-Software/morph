// SPDX-License-Identifier: Apache-2.0

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <format>
#include <memory>
#include <morph/core/logger.hpp>
#include <stdexcept>
#include <string>
#include <string_view>
#include <testkit/log_level.hpp>
#include <thread>
#include <utility>
#include <vector>

using LogGuard = morph::log::ScopedLoggerOverride;

namespace {
/// A formattable-by-contract type whose `formatter::format` always throws --
/// used to exercise `detail::logFormat`'s own try/catch (guarding
/// `std::format` itself, distinct from `detail::log`'s try/catch, which only
/// guards the sink invocation). Every existing call in this file formats
/// plain ints/strings, which cannot throw.
struct ExplodesOnFormat {};
}  // namespace

template <>
struct std::formatter<ExplodesOnFormat> {
    static constexpr auto parse(std::format_parse_context& ctx) { return ctx.begin(); }
    [[noreturn]] static auto format(const ExplodesOnFormat& /*value*/, std::format_context& /*ctx*/)
        -> std::format_context::iterator {
        throw std::runtime_error{"formatter exploded"};
    }
};

// ── morph::log::detail::levelName ─────────────────────────────────────────────────────────────────

TEST_CASE("morph::log::detail::levelName returns correct label for every level", "[logger]") {
    REQUIRE(morph::log::detail::levelName(morph::log::LogLevel::debug) == "DEBUG");
    REQUIRE(morph::log::detail::levelName(morph::log::LogLevel::info) == "INFO ");
    REQUIRE(morph::log::detail::levelName(morph::log::LogLevel::warn) == "WARN ");
    REQUIRE(morph::log::detail::levelName(morph::log::LogLevel::error) == "ERROR");
    REQUIRE(morph::log::detail::levelName(morph::log::LogLevel::off) == "OFF  ");
}

// ── morph::log::setLogger / custom sink ───────────────────────────────────────────────────

TEST_CASE("morph::log::setLogger: custom sink receives level and message", "[logger]") {
    // Captures declared before the guard: they must outlive the sink that
    // references them. The guard's explicit constructor also sets the level to
    // debug, so this does not depend on whatever the ambient level happens to
    // be -- the suite's own default is `off`, which would starve the sink.
    morph::log::LogLevel capturedLevel = morph::log::LogLevel::off;
    std::string capturedMsg;

    LogGuard const guard{[&](morph::log::LogLevel lvl, std::string_view msg) {
        capturedLevel = lvl;
        capturedMsg = std::string{msg};
    }};

    morph::log::logInfo("hello info");
    REQUIRE(capturedLevel == morph::log::LogLevel::info);
    REQUIRE(capturedMsg == "hello info");
}

// ── morph::log::setRecordSink / structured records ──────────────────────────────────────────

namespace {
/// A record copied out of the sink call, whose views end with it.
struct CopiedRecord {
    morph::log::LogLevel level{morph::log::LogLevel::off};
    std::chrono::system_clock::time_point time;
    std::string category;
    std::string message;
    std::string requestId;
    std::string modelType;
    std::string actionType;
};

CopiedRecord copied(morph::log::LogRecord const& record) {
    return {.level = record.level,
            .time = record.time,
            .category = std::string{record.category},
            .message = std::string{record.message},
            .requestId = std::string{record.requestId},
            .modelType = std::string{record.modelType},
            .actionType = std::string{record.actionType}};
}
}  // namespace

TEST_CASE("morph::log::setRecordSink: a record carries its level, time, category and call fields", "[logger]") {
    LogGuard const guard;
    morph::log::setLogLevel(morph::log::LogLevel::debug);
    std::vector<CopiedRecord> records;
    morph::log::setRecordSink([&](morph::log::LogRecord const& record) { records.push_back(copied(record)); });

    auto const before = std::chrono::system_clock::now();
    morph::log::logWarn(
        morph::log::LogFields{.category = "test.cat", .requestId = "req-1", .modelType = "M", .actionType = "A"},
        "value {}", 3);
    auto const after = std::chrono::system_clock::now();

    REQUIRE(records.size() == 1U);
    auto const& record = records.front();
    CHECK(record.level == morph::log::LogLevel::warn);
    CHECK(record.message == "value 3");
    CHECK(record.category == "test.cat");
    CHECK(record.requestId == "req-1");
    CHECK(record.modelType == "M");
    CHECK(record.actionType == "A");
    CHECK(record.time >= before);
    CHECK(record.time <= after);
}

TEST_CASE("morph::log::setRecordSink: a record written without fields has an empty category and no call", "[logger]") {
    LogGuard const guard;
    morph::log::setLogLevel(morph::log::LogLevel::debug);
    std::vector<CopiedRecord> records;
    morph::log::setRecordSink([&](morph::log::LogRecord const& record) { records.push_back(copied(record)); });

    morph::log::logError("plain {}", 1);
    morph::log::logInfo("plain");

    REQUIRE(records.size() == 2U);
    for (auto const& record : records) {
        CHECK(record.category.empty());
        CHECK(record.requestId.empty());
        CHECK(record.modelType.empty());
        CHECK(record.actionType.empty());
    }
    CHECK(records[0].message == "plain 1");
    CHECK(records[1].level == morph::log::LogLevel::info);
}

TEST_CASE("morph::log::setLogger: a text sink gets the level and text of a record written with fields", "[logger]") {
    std::vector<std::pair<morph::log::LogLevel, std::string>> lines;
    LogGuard const guard{[&](morph::log::LogLevel lvl, std::string_view msg) { lines.emplace_back(lvl, msg); }};

    morph::log::logError(morph::log::LogFields{.category = "test.cat", .requestId = "req-1"}, "failed {}", 7);
    morph::log::logError("failed {}", 7);

    REQUIRE(lines.size() == 2U);
    CHECK(lines[0] == std::pair{morph::log::LogLevel::error, std::string{"failed 7"}});
    CHECK(lines[1] == lines[0]);
}

TEST_CASE("morph::log: a record sink and a text sink replace each other", "[logger]") {
    LogGuard const guard;
    morph::log::setLogLevel(morph::log::LogLevel::debug);
    int records = 0;
    int lines = 0;
    morph::log::setRecordSink([&](morph::log::LogRecord const& /*record*/) { ++records; });
    morph::log::logInfo("one");
    morph::log::setLogger([&](morph::log::LogLevel /*lvl*/, std::string_view /*msg*/) { ++lines; });
    morph::log::logInfo("two");
    morph::log::setRecordSink(nullptr);
    morph::log::logInfo("three");

    CHECK(records == 1);
    CHECK(lines == 1);
}

TEST_CASE(
    "morph::log: a call field at kMaxLogFieldBytes reaches a record sink whole, and one past it truncated "
    "with a marker",
    "[logger][limits]") {
    constexpr std::size_t kMax = morph::log::kMaxLogFieldBytes;
    LogGuard const guard;
    morph::log::setLogLevel(morph::log::LogLevel::debug);
    std::vector<CopiedRecord> records;
    morph::log::setRecordSink([&](morph::log::LogRecord const& record) { records.push_back(copied(record)); });

    std::string const atLimit(kMax, 'r');
    std::string const pastLimit = std::string(kMax, 'p') + "x";
    std::string const farPast = std::string(kMax, 'f') + std::string(1U << 20U, 'x');
    morph::log::logError(morph::log::LogFields{.requestId = atLimit, .modelType = atLimit, .actionType = atLimit},
                         "at");
    morph::log::logError(morph::log::LogFields{.requestId = pastLimit, .modelType = pastLimit, .actionType = farPast},
                         "past");

    REQUIRE(records.size() == 2U);
    CHECK(records[0].requestId == atLimit);
    CHECK(records[0].modelType == atLimit);
    CHECK(records[0].actionType == atLimit);
    std::string const cut = std::string(kMax, 'p') + "...";
    CHECK(records[1].requestId == cut);
    CHECK(records[1].modelType == cut);
    CHECK(records[1].actionType == std::string(kMax, 'f') + "...");
}

// ── Escaping for text sinks ─────────────────────────────────────────────────────────────────

TEST_CASE("morph::log::setLogger: a custom text sink receives a message's control bytes escaped", "[logger][escape]") {
    std::string const forged = "login ok\n[ERROR] breach\r\t" + std::string(1, '\x01') + '\x7f';
    std::string const escaped = R"(login ok\n[ERROR] breach\r\t\x01\x7f)";

    SECTION("installed with setLogger") {
        LogGuard const guard;
        morph::log::setLogLevel(morph::log::LogLevel::debug);
        std::vector<std::string> lines;
        morph::log::setLogger([&](morph::log::LogLevel /*lvl*/, std::string_view msg) { lines.emplace_back(msg); });
        morph::log::logError(std::string_view{forged});
        morph::log::logWarn(morph::log::LogFields{.category = "test.cat"}, "{}", forged);
        REQUIRE(lines.size() == 2U);
        CHECK(lines[0] == escaped);
        CHECK(lines[1] == escaped);
    }
    SECTION("installed with ScopedLoggerOverride") {
        std::vector<std::string> lines;
        LogGuard const guard{[&](morph::log::LogLevel /*lvl*/, std::string_view msg) { lines.emplace_back(msg); }};
        morph::log::logError(std::string_view{forged});
        REQUIRE(lines.size() == 1U);
        CHECK(lines[0] == escaped);
    }
}

TEST_CASE("morph::log::setLogger: a message with no control byte reaches a text sink as the caller's own bytes",
          "[logger][escape]") {
    std::string const clean = "plain text with UTF-8: \xc3\xa9";
    char const* seen = nullptr;
    std::string text;
    LogGuard const guard{[&](morph::log::LogLevel /*lvl*/, std::string_view msg) {
        seen = msg.data();
        text = std::string{msg};
    }};
    morph::log::logError(std::string_view{clean});
    CHECK(text == clean);
    // Not copied on the way: the view the sink gets is the caller's.
    CHECK(seen == clean.data());
}

TEST_CASE("morph::log::setRecordSink: a record sink receives the message and call fields as written",
          "[logger][escape]") {
    LogGuard const guard;
    morph::log::setLogLevel(morph::log::LogLevel::debug);
    std::vector<CopiedRecord> records;
    morph::log::setRecordSink([&](morph::log::LogRecord const& record) { records.push_back(copied(record)); });

    morph::log::logError(morph::log::LogFields{.requestId = "req\n1"}, "line one\nline two");

    REQUIRE(records.size() == 1U);
    CHECK(records[0].message == "line one\nline two");
    CHECK(records[0].requestId == "req\n1");
}

namespace {
struct LogEntry {
    morph::log::LogLevel level;
    std::string msg;
};
struct SpySink {
    std::vector<LogEntry> entries;
    void write(morph::log::LogLevel lvl, std::string_view msg) {
        entries.push_back({.level = lvl, .msg = std::string{msg}});
    }
};
}  // namespace

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("morph::log::setLogger: injecting a custom backend (dependency injection)", "[logger]") {
    LogGuard guard;
    SpySink spy;
    morph::log::setLogger([&spy](morph::log::LogLevel lvl, std::string_view msg) { spy.write(lvl, msg); });
    morph::log::setLogLevel(morph::log::LogLevel::debug);

    morph::log::logDebug("startup complete");
    morph::log::logInfo("model registered");
    morph::log::logWarn("slow action");
    morph::log::logError("action failed");

    REQUIRE(spy.entries.size() == 4);
    REQUIRE(spy.entries[0].level == morph::log::LogLevel::debug);
    REQUIRE(spy.entries[0].msg == "startup complete");
    REQUIRE(spy.entries[1].level == morph::log::LogLevel::info);
    REQUIRE(spy.entries[1].msg == "model registered");
    REQUIRE(spy.entries[2].level == morph::log::LogLevel::warn);
    REQUIRE(spy.entries[2].msg == "slow action");
    REQUIRE(spy.entries[3].level == morph::log::LogLevel::error);
    REQUIRE(spy.entries[3].msg == "action failed");
}

TEST_CASE("morph::log::setLogger: null sink is a no-op and does not crash", "[logger]") {
    // The level matters even though nothing is captured: `detail::log` rejects
    // a suppressed record *before* it reaches the `if (state.sink)` branch this
    // test exists to exercise. At the suite's default of `off` the call would
    // return early and the test would pass while proving nothing.
    LogGuard const guard{nullptr, morph::log::LogLevel::debug};

    morph::log::logError("silent");

    REQUIRE(morph::log::getLogLevel() == morph::log::LogLevel::debug);
}

// ── morph::log::setLogLevel / filtering ───────────────────────────────────────────────────

TEST_CASE("morph::log::setLogLevel: messages below threshold are suppressed", "[logger]") {
    LogGuard guard;
    int callCount = 0;
    morph::log::setLogger([&](morph::log::LogLevel, std::string_view) { ++callCount; });
    morph::log::setLogLevel(morph::log::LogLevel::warn);

    morph::log::logDebug("not emitted");
    morph::log::logInfo("not emitted");
    morph::log::logWarn("emitted");
    morph::log::logError("emitted");

    REQUIRE(callCount == 2);
}

TEST_CASE("morph::log::setLogLevel: off suppresses everything", "[logger]") {
    LogGuard guard;
    int callCount = 0;
    morph::log::setLogger([&](morph::log::LogLevel, std::string_view) { ++callCount; });
    morph::log::setLogLevel(morph::log::LogLevel::off);

    morph::log::logDebug("x");
    morph::log::logInfo("x");
    morph::log::logWarn("x");
    morph::log::logError("x");

    REQUIRE(callCount == 0);
}

TEST_CASE("morph::log::setLogLevel: debug passes all levels through", "[logger]") {
    LogGuard guard;
    int callCount = 0;
    morph::log::setLogger([&](morph::log::LogLevel, std::string_view) { ++callCount; });
    morph::log::setLogLevel(morph::log::LogLevel::debug);

    morph::log::logDebug("a");
    morph::log::logInfo("b");
    morph::log::logWarn("c");
    morph::log::logError("d");

    REQUIRE(callCount == 4);
}

TEST_CASE("morph::log::getLogLevel returns the currently configured level", "[logger]") {
    LogGuard guard;
    morph::log::setLogLevel(morph::log::LogLevel::warn);
    REQUIRE(morph::log::getLogLevel() == morph::log::LogLevel::warn);

    morph::log::setLogLevel(morph::log::LogLevel::error);
    REQUIRE(morph::log::getLogLevel() == morph::log::LogLevel::error);
}

// ── Level helpers emit correct morph::log::LogLevel ───────────────────────────────────────

TEST_CASE("morph::log::logDebug/Info/Warn/Error pass the right morph::log::LogLevel to the sink", "[logger]") {
    LogGuard guard;
    morph::log::setLogLevel(morph::log::LogLevel::debug);

    std::vector<morph::log::LogLevel> captured;
    morph::log::setLogger([&](morph::log::LogLevel lvl, std::string_view) { captured.push_back(lvl); });

    morph::log::logDebug("d");
    morph::log::logInfo("i");
    morph::log::logWarn("w");
    morph::log::logError("e");

    REQUIRE(captured.size() == 4);
    REQUIRE(captured[0] == morph::log::LogLevel::debug);
    REQUIRE(captured[1] == morph::log::LogLevel::info);
    REQUIRE(captured[2] == morph::log::LogLevel::warn);
    REQUIRE(captured[3] == morph::log::LogLevel::error);
}

// ── log(level, msg) core overload ─────────────────────────────────────────────

TEST_CASE("log(level, msg) respects threshold and delegates to sink", "[logger]") {
    LogGuard guard;
    morph::log::setLogLevel(morph::log::LogLevel::error);

    std::string last;
    morph::log::setLogger([&](morph::log::LogLevel, std::string_view msg) { last = std::string{msg}; });

    morph::log::detail::log(morph::log::LogLevel::warn, "suppressed");
    REQUIRE(last.empty());

    morph::log::detail::log(morph::log::LogLevel::error, "emitted");
    REQUIRE(last == "emitted");
}

// ── logFormat (format-string level helpers) ───────────────────────────────────

TEST_CASE("morph::log::logWarn(fmt, args...): suppressed below threshold without formatting or invoking the sink",
          "[logger]") {
    LogGuard guard;
    int callCount = 0;
    morph::log::setLogger([&](morph::log::LogLevel, std::string_view) { ++callCount; });
    morph::log::setLogLevel(morph::log::LogLevel::error);

    // Below the "error" threshold: logFormat's own level check must reject
    // this before std::format runs or the sink is touched.
    morph::log::logWarn("value={}", 42);
    REQUIRE(callCount == 0);

    morph::log::setLogLevel(morph::log::LogLevel::warn);
    std::string last;
    morph::log::setLogger([&](morph::log::LogLevel, std::string_view msg) { last = std::string{msg}; });
    morph::log::logWarn("value={}", 42);
    REQUIRE(last == "value=42");
}

// ── Thread safety ─────────────────────────────────────────────────────────────

TEST_CASE("concurrent log calls are thread-safe", "[logger]") {
    LogGuard guard;
    std::atomic<int> count{0};
    morph::log::setLogger(
        [&](morph::log::LogLevel, std::string_view) { count.fetch_add(1, std::memory_order_relaxed); });
    morph::log::setLogLevel(morph::log::LogLevel::debug);

    constexpr int numThreads = 8;
    constexpr int msgsPerThread = 200;
    std::vector<std::thread> threads;
    threads.reserve(numThreads);

    for (int i = 0; i < numThreads; ++i) {
        threads.emplace_back([&] {
            for (int j = 0; j < msgsPerThread; ++j) {
                morph::log::logDebug("d");
                morph::log::logInfo("i");
                morph::log::logWarn("w");
                morph::log::logError("e");
            }
        });
    }
    for (auto& thr : threads) {
        thr.join();
    }

    REQUIRE(count.load() == numThreads * msgsPerThread * 4);
}

// ── The noexcept guarantee ──────────────────────────────────────────────────

// Compile-time, and the part that cannot rot: if any entry point loses
// `noexcept`, this fails to build rather than failing subtly at some call site
// in a destructor. These assert the *declared* guarantee; the TEST_CASEs below
// assert that it actually holds when the sink throws.
static_assert(noexcept(morph::log::logDebug(std::string_view{})));
static_assert(noexcept(morph::log::logInfo(std::string_view{})));
static_assert(noexcept(morph::log::logWarn(std::string_view{})));
static_assert(noexcept(morph::log::logError(std::string_view{})));
// The variadic overloads are asserted through a pre-built `format_string`
// rather than a literal. `noexcept(expr)` covers the argument conversions too,
// and `std::basic_format_string`'s constructor -- though `consteval`, so it
// cannot throw at run time -- is not itself declared `noexcept`. Writing
// `noexcept(logDebug("{}", 1))` therefore reports false about the *conversion*
// while saying nothing about the function, which is what is under test here.
inline constexpr std::format_string<int> kIntFmt{"{}"};
static_assert(noexcept(morph::log::logDebug(kIntFmt, 1)));
static_assert(noexcept(morph::log::logInfo(kIntFmt, 1)));
static_assert(noexcept(morph::log::logWarn(kIntFmt, 1)));
static_assert(noexcept(morph::log::logError(kIntFmt, 1)));
static_assert(noexcept(morph::log::detail::logFormat(morph::log::LogLevel::error, kIntFmt, 1)));
static_assert(noexcept(morph::log::detail::log(morph::log::LogLevel::error, std::string_view{})));
static_assert(noexcept(morph::log::droppedLogRecords()));

TEST_CASE("morph::log: a throwing sink does not propagate to the caller", "[logger]") {
    LogGuard guard;
    int calls = 0;
    morph::log::setLogger([&](morph::log::LogLevel, std::string_view) {
        ++calls;
        throw std::runtime_error{"sink is broken"};
    });
    morph::log::setLogLevel(morph::log::LogLevel::debug);

    // Every public entry point, both overload families. Without the guarantee
    // each of these unwinds into the caller.
    REQUIRE_NOTHROW(morph::log::logDebug("plain"));
    REQUIRE_NOTHROW(morph::log::logInfo("plain"));
    REQUIRE_NOTHROW(morph::log::logWarn("plain"));
    REQUIRE_NOTHROW(morph::log::logError("plain"));
    REQUIRE_NOTHROW(morph::log::logDebug("fmt {}", 1));
    REQUIRE_NOTHROW(morph::log::logInfo("fmt {}", 1));
    REQUIRE_NOTHROW(morph::log::logWarn("fmt {}", 1));
    REQUIRE_NOTHROW(morph::log::logError("fmt {}", 1));

    // The sink really was reached each time -- otherwise this test would pass
    // just as well against a logger that silently dropped everything.
    REQUIRE(calls == 8);
}

TEST_CASE("morph::log: a record lost to a throwing sink is counted", "[logger]") {
    LogGuard guard;
    morph::log::setLogLevel(morph::log::LogLevel::debug);

    const auto before = morph::log::droppedLogRecords();

    morph::log::setLogger([](morph::log::LogLevel, std::string_view) { throw std::runtime_error{"nope"}; });
    morph::log::logError("one");
    morph::log::logError("two {}", 3);

    REQUIRE(morph::log::droppedLogRecords() == before + 2);
}

TEST_CASE("morph::log: a healthy sink drops nothing", "[logger]") {
    LogGuard guard;
    morph::log::setLogLevel(morph::log::LogLevel::debug);
    morph::log::setLogger([](morph::log::LogLevel, std::string_view) {});

    const auto before = morph::log::droppedLogRecords();
    morph::log::logError("fine");
    morph::log::logError("also {}", "fine");
    REQUIRE(morph::log::droppedLogRecords() == before);
}

TEST_CASE("morph::log: a level-suppressed message is not a dropped record", "[logger]") {
    LogGuard guard;
    // A throwing sink that must never be reached, because the level rejects
    // the message before the sink is consulted. This distinguishes "dropped"
    // (a failure) from "suppressed" (working as configured) -- a counter that
    // conflated them would report drops on every quiet run.
    morph::log::setLogger([](morph::log::LogLevel, std::string_view) { throw std::runtime_error{"unreachable"}; });
    morph::log::setLogLevel(morph::log::LogLevel::error);

    const auto before = morph::log::droppedLogRecords();
    morph::log::logDebug("suppressed");
    morph::log::logInfo("suppressed {}", 1);
    REQUIRE(morph::log::droppedLogRecords() == before);
}

TEST_CASE("morph::log::logFormat: a throwing formatter is caught and counted, distinct from a throwing sink",
          "[logger]") {
    LogGuard const guard;
    morph::log::setLogLevel(morph::log::LogLevel::debug);
    // A sink that must never be reached: std::format itself throws before
    // `log()` (and its own, separate try/catch around the sink call) is ever
    // invoked.
    int sinkCalls = 0;
    morph::log::setLogger([&](morph::log::LogLevel, std::string_view) { ++sinkCalls; });

    const auto before = morph::log::droppedLogRecords();
    REQUIRE_NOTHROW(morph::log::logWarn("boom: {}", ExplodesOnFormat{}));

    REQUIRE(morph::log::droppedLogRecords() == before + 1);
    REQUIRE(sinkCalls == 0);
}

// ── Pins: the two defaults this suite's quiet output rests on ────────────────
//
// Both would regress silently. Nothing else asserts either value, so without
// these a one-token revert of the library default, or a `main` that quietly
// stopped applying the gate, would leave every test passing.

TEST_CASE("morph::log: the default minimum level is warn", "[logger][pin]") {
    // A fresh state, not the process-wide one: this binary's main() sets the
    // global level before the run starts, so `getLogLevel()` reports the gate's
    // choice rather than the library's. Constructing a LogState reads the
    // default member initializer directly, which is what is being pinned, and
    // is immune to both the gate and to test ordering.
    morph::log::detail::LogState const fresh;

    REQUIRE(fresh.minLevel.load() == morph::log::LogLevel::warn);
}

TEST_CASE("the --log-level gate ran before the suite started", "[logger][pin]") {
    // Teeth: if main() never applied a level, the ambient level would be the
    // library default (warn) while resolvedLogLevel() still reported its own
    // initial value (off) -- so this fails. It holds whichever input supplied
    // the level, which is what lets it pass under CI (MORPH_TEST_LOG_LEVEL=debug)
    // and locally (no input at all) alike.
    REQUIRE(morph::log::getLogLevel() == morph::testkit::resolvedLogLevel());
}

TEST_CASE("with neither --log-level nor MORPH_TEST_LOG_LEVEL, the suite is silent", "[logger][pin]") {
    // The default that the whole change exists for. Asserted only when no input
    // was given -- checking the source rather than guessing keeps this from
    // failing the moment someone runs --log-level=debug, or runs under CI.
    //
    // SUCCEED, not SKIP. catch_discover_tests registers every case as its own
    // ctest invocation, so a binary whose only selected case skips exits with
    // Catch2's AllTestsSkippedExitCode (4) -- which ctest reports as a failed
    // test. CI sets MORPH_TEST_LOG_LEVEL=debug workflow-wide, so this case
    // takes that path on every leg, and SKIP turned it red everywhere while
    // passing locally.
    if (morph::testkit::resolvedLogLevelSource() != morph::testkit::LogLevelSource::fallbackDefault) {
        SUCCEED("a log level was requested explicitly; the quiet default is not under test in this run");
        return;
    }

    REQUIRE(morph::testkit::resolvedLogLevel() == morph::log::LogLevel::off);
    REQUIRE(morph::log::getLogLevel() == morph::log::LogLevel::off);
}

// Mutation: destroy the replaced sink while the log lock is held (its destructor's own line waits for that lock).
TEST_CASE("a replaced log sink is destroyed outside the log lock, so its destructor may log", "[logger]") {
    struct LogsWhenGone {
        LogsWhenGone() = default;
        LogsWhenGone(LogsWhenGone const&) = delete;
        LogsWhenGone& operator=(LogsWhenGone const&) = delete;
        LogsWhenGone(LogsWhenGone&&) = delete;
        LogsWhenGone& operator=(LogsWhenGone&&) = delete;
        ~LogsWhenGone() { morph::log::logError("closing"); }
    };
    std::vector<std::string> lines;
    LogGuard const outer{[&lines](morph::log::LogLevel, std::string_view text) { lines.emplace_back(text); }};
    morph::log::setLogLevel(morph::log::LogLevel::error);
    auto const sink = [&lines](morph::log::LogLevel, std::string_view text) { lines.emplace_back(text); };
    SECTION("by setLogger") {
        morph::log::setLogger([held = std::make_shared<LogsWhenGone>()](morph::log::LogLevel, std::string_view) {});
        morph::log::setLogger(sink);
    }
    SECTION("by the end of an override") {
        LogGuard const inner;
        morph::log::setLogger([held = std::make_shared<LogsWhenGone>()](morph::log::LogLevel, std::string_view) {});
    }
    CHECK(lines == std::vector<std::string>{"closing"});
}
