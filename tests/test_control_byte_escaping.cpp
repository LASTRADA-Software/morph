// SPDX-License-Identifier: Apache-2.0
//
// Verifies that writers on caller-supplied strings apply the same control-byte
// escaping morph::wire::encode applies via morph::wire::detail::EscapingWriteOpts
// (see docs/spec/session/session.md and docs/spec/security.md):
//   - morph::journal::toJson(LogEntry)             (journal/action_log.hpp)
//   - morph::offline::detail::toJson(FileQueueRecord) (offline/file_offline_queue.hpp)
//   - morph::session::TokenIssuer::issue(SessionToken) (session/session_auth.hpp)
//   - morph::wire::makeEvent                       (core/wire.hpp)
//   - morph::effects::detail::collectKey           (core/changes.hpp)
//   - morph::ui::detail::jsonString                (ui/shell_parts.hpp)
//   - morph::forms::detail::engine::toJson         (forms/engine/detail/text.hpp)
//
// glaze 7.4 leaves ASCII control bytes (0x00-0x1F) unescaped by default, which
// produces invalid JSON (RFC 8259 requires them escaped) that a later
// glz::read_json either fails outright or, worse, silently corrupts when the
// same string also contains a `\` or `"` earlier (glaze's chunked writer path
// rewrites a control byte as two 0x00 bytes in that case).

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <glaze/glaze.hpp>
#include <morph/core/changes.hpp>
#include <morph/core/wire.hpp>
#include <morph/forms/engine/detail/text.hpp>
#include <morph/journal/action_log.hpp>
#include <morph/journal/action_log_json.hpp>
#include <morph/offline/file_offline_queue.hpp>
#include <morph/session/session_auth.hpp>
#include <morph/ui/shell_parts.hpp>
#include <morph/util/json_write.hpp>
#include <string>
#include <vector>

#include "test_support.hpp"

namespace {

// A function, not a namespace-scope object, matching test_wire_hardening.cpp's
// own rationale: a static-storage std::string could throw before main().
std::string ctl() { return std::string("a") + static_cast<char>(0x0B) + "b"; }

std::filesystem::path tempQueuePath() {
    static std::atomic<int> counter{0};
    auto const now = std::chrono::steady_clock::now().time_since_epoch().count();
    return std::filesystem::temp_directory_path() /
           ("morph_control_byte_escaping_test_" + std::to_string(now) + "_" + std::to_string(++counter) + ".ndjson");
}

}  // namespace

// ── journal::LogEntry ────────────────────────────────────────────────────────

TEST_CASE("journal::toJson escapes control bytes in LogEntry string fields so fromJson round-trips",
          "[control_byte_escaping][journal]") {
    morph::journal::LogEntry entry{
        .seq = 1,
        .modelType = "M",
        .entityKey = ctl(),
        .actionType = "A",
        .payload = ctl(),
        .result = {},
        .outcome = morph::journal::Outcome::Failed,
        .error = ctl(),
        .principal = ctl(),
        .timestampMs = 0,
    };
    std::string json;
    REQUIRE_NOTHROW(json = morph::journal::toJson(entry));

    morph::journal::LogEntry back;
    REQUIRE_NOTHROW(back = morph::journal::fromJson(json));
    CHECK(back.entityKey == ctl());
    CHECK(back.payload == ctl());
    CHECK(back.error == ctl());
    CHECK(back.principal == ctl());
}

TEST_CASE("journal::toJson escapes a control byte alongside an escaped character without corrupting it",
          "[control_byte_escaping][journal]") {
    // Regression guard for glaze's corrupting fast path (see test_wire_hardening.cpp's
    // identical case for wire::encode): a `\` earlier in the same string sends
    // the unescaped writer down a path that mangles a later control byte into
    // two 0x00 bytes instead of merely producing invalid JSON.
    std::string payload = "\\x";
    payload.push_back(static_cast<char>(0x0B));
    payload += "\"tail";

    morph::journal::LogEntry entry{
        .seq = 1,
        .modelType = "M",
        .entityKey = {},
        .actionType = "A",
        .payload = payload,
        .result = {},
        .outcome = morph::journal::Outcome::Succeeded,
        .error = {},
        .principal = {},
        .timestampMs = 0,
        .idempotencyKey = {},
    };
    std::string json;
    REQUIRE_NOTHROW(json = morph::journal::toJson(entry));

    morph::journal::LogEntry back;
    REQUIRE_NOTHROW(back = morph::journal::fromJson(json));
    CHECK(back.payload == payload);
}

// ── offline::FileOfflineQueue (FileQueueRecord) ─────────────────────────────

TEST_CASE("FileOfflineQueue: a control byte in payload survives being written and reopened",
          "[control_byte_escaping][file_queue]") {
    auto path = tempQueuePath();
    std::filesystem::remove(path);
    std::string payload = ctl();
    {
        morph::offline::FileOfflineQueue queue{morph::testing::storageOwner(), path};
        // A second, ordinary item after the control-byte one so the
        // control-byte line is NOT the trailing line — FileOfflineQueue
        // tolerates (skips) a malformed *trailing* line as a torn-write
        // heuristic, but rethrows on any earlier malformed line, so this
        // shape exercises the escaping path itself rather than the
        // torn-line tolerance.
        (void)queue.enqueue(payload);
        (void)queue.enqueue("second");
    }  // close the file handle before reopening/removing -- required on Windows

    std::vector<morph::offline::QueueItem> items;
    {
        morph::offline::FileOfflineQueue const reopened{morph::testing::storageOwner(), path};
        items = reopened.drain();
    }  // close the file handle before removing -- required on Windows
    REQUIRE(items.size() == 2);
    CHECK(items[0].payload == payload);
    CHECK(items[1].payload == "second");

    std::filesystem::remove(path);
}

// ── session::TokenIssuer ─────────────────────────────────────────────────────

TEST_CASE("TokenIssuer::issue escapes control bytes in principal/roles so the token verifies",
          "[control_byte_escaping][session_auth]") {
    const std::string secret = "ctl-byte-secret";
    const morph::session::TokenIssuer issuer{secret};
    const morph::session::TokenVerifier verifier{secret};

    const morph::session::SessionToken claims{
        .principal = ctl(),
        .issuedAtMs = 0,
        .expiresAtMs = 9'999'999'999'999,
        .roles = {ctl()},
    };
    std::string token;
    REQUIRE_NOTHROW(token = issuer.issue(claims));

    const auto verified = verifier.verify(token, 1000);
    REQUIRE(verified.has_value());
    CHECK(verified->principal == ctl());
    REQUIRE(verified->roles.size() == 1);
    CHECK(verified->roles[0] == ctl());
}

// ── Writers that go through morph::json::write ──────────────────────────────

namespace {

// A control byte alone, and after a quote and a backslash: the second sends glaze's unescaped writer down the path
// that rewrites the byte instead of only leaving it raw.
std::vector<std::string> controlTexts() {
    return {ctl(), std::string{"say \"hi\\"} + static_cast<char>(0x0B) + "there"};
}

// @p json read back as a string, or a marker when glaze's reader refuses it.
std::string readString(std::string const& json) {
    std::string back;
    if (auto const failed = glz::read_json(back, json)) {
        return "<refused: " + glz::format_error(failed, json) + ">";
    }
    return back;
}

}  // namespace

// A value whose glaze writer always fails, as a custom writer does for a value it cannot represent. External linkage,
// so the specialization below can name it.
struct UnwritableJson {};

template <>
struct glz::to<glz::JSON, UnwritableJson> {
    template <auto Opts>
    static void op(auto&& /*value*/, glz::is_context auto&& ctx, auto&&... /*args*/) {
        ctx.error = glz::error_code::syntax_error;
    }
};

// Mutation: return the text whatever glaze reported in `json::write` (the call has a value).
TEST_CASE("json::write reports the writer's error instead of text", "[control_byte_escaping][json_write]") {
    auto const written = morph::json::write(UnwritableJson{});
    REQUIRE_FALSE(written.has_value());
    CHECK(written.error().ec == glz::error_code::syntax_error);
}

// Mutation: write the body with glz::write_json in `wire::makeEvent` (the topic does not read back).
TEST_CASE("wire::makeEvent escapes a control byte in the topic so the body reads back",
          "[control_byte_escaping][wire]") {
    for (std::string const& text : controlTexts()) {
        auto const env = morph::wire::makeEvent(text, R"({"n":1})");
        morph::wire::EventBody body;
        REQUIRE_FALSE(glz::read_json(body, env.body));
        CHECK(body.topic == text);
        CHECK(body.payload.str == R"({"n":1})");
    }
}

// Mutation: write the key with glz::write_json in `effects::detail::collectKey` (the key does not read back).
TEST_CASE("effects: a record's text key keeps a control byte when it is collected",
          "[control_byte_escaping][effects]") {
    for (std::string const& text : controlTexts()) {
        std::string const quoted = morph::json::write(text).value();
        morph::effects::detail::ResultJson record;
        REQUIRE_FALSE(glz::read_json(record, R"({"id":)" + quoted + "}"));
        std::vector<glz::raw_json> keys;
        morph::effects::detail::collectKey(record, "id", keys);
        REQUIRE(keys.size() == 1);
        CHECK(readString(keys.front().str) == text);
    }
}

// Mutation: quote with glz::write_json in `ui::detail::jsonString` (the literal does not read back).
TEST_CASE("ui::detail::jsonString quotes a control byte as an escape", "[control_byte_escaping][shell_parts]") {
    for (std::string const& text : controlTexts()) {
        CHECK(readString(morph::ui::detail::jsonString(text)) == text);
    }
}

// Mutation: write the DOM with glz::write_json in `forms::detail::engine::toJson` (the text does not read back).
TEST_CASE("forms engine toJson escapes a control byte in a string value", "[control_byte_escaping][forms]") {
    for (std::string const& text : controlTexts()) {
        morph::forms::detail::engine::Json value;
        value["name"] = text;
        morph::forms::detail::engine::Json back;
        REQUIRE_FALSE(glz::read_json(back, morph::forms::detail::engine::toJson(value)));
        REQUIRE(back.contains("name"));
        CHECK(back["name"].get<std::string>() == text);
    }
}
