// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <morph/session/session.hpp>
#include <morph/session/session_auth.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "oom_injector.hpp"

using morph::session::AuthError;
using morph::session::hmacSha256;
using morph::session::SessionToken;
using morph::session::SigningAuthorizer;
using morph::session::TokenIssuer;
using morph::session::TokenVerifier;

namespace {

std::string toHex(std::string_view bytes) {
    static constexpr std::string_view kHex = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (const char chr : bytes) {
        const auto val = static_cast<unsigned char>(chr);
        out.push_back(kHex.at(val >> 4));
        out.push_back(kHex.at(val & 0x0f));
    }
    return out;
}

// A fixed clock so token-expiry tests are deterministic.
constexpr int64_t kNow = 1'700'000'000'000;  // ms since epoch
constexpr auto fixedClock = [] { return kNow; };

SessionToken sampleClaims(std::string principal, std::vector<std::string> roles = {}) {
    return SessionToken{.principal = std::move(principal),
                        .issuedAtMs = kNow,
                        .expiresAtMs = kNow + 60'000,
                        .roles = std::move(roles)};
}

}  // namespace

TEST_CASE("sha256 matches FIPS 180-4 known-answer vectors", "[session_auth][crypto]") {
    REQUIRE(toHex(morph::session::detail::sha256("abc")) ==
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    REQUIRE(toHex(morph::session::detail::sha256("")) ==
            "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    // A multi-block message (> 64 bytes) exercises the chunk loop.
    REQUIRE(toHex(morph::session::detail::sha256("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")) ==
            "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
}

TEST_CASE("hmacSha256 matches RFC 4231 test case 2", "[session_auth][crypto]") {
    REQUIRE(toHex(hmacSha256("Jefe", "what do ya want for nothing?")) ==
            "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
}

TEST_CASE("base64url uses the url-safe alphabet without padding", "[session_auth][crypto]") {
    const auto encoded = morph::session::detail::base64UrlEncode(std::string_view{"\x00\x01\x02\xff", 4});
    REQUIRE_FALSE(encoded.contains('+'));
    REQUIRE_FALSE(encoded.contains('/'));
    REQUIRE_FALSE(encoded.contains('='));
}

TEST_CASE("base64url round-trips every remainder length", "[session_auth][crypto]") {
    for (const std::string_view sample : {"", "f", "fo", "foo", "foob", "fooba", "foobar"}) {
        const auto decoded = morph::session::detail::base64UrlDecode(morph::session::detail::base64UrlEncode(sample));
        REQUIRE(decoded.value() == std::string{sample});
    }
}

TEST_CASE("base64url rejects invalid characters", "[session_auth][crypto]") {
    // "has space" is 9 characters -- 9 % 4 == 1 -- so this is rejected by the
    // impossible-length guard (session_auth.hpp:228) before the per-character
    // loop ever runs; the alphabet check itself (223/236-238) was never
    // exercised anywhere in the suite (~87.5k characters decoded, never once
    // an out-of-alphabet one). "ab+d" is 4 characters (a valid length) and
    // contains '+', which is not in the url-safe alphabet (only '-'/'_' are),
    // so this reaches and fails the per-character check specifically.
    REQUIRE_FALSE(morph::session::detail::base64UrlDecode("has space").has_value());
    REQUIRE_FALSE(morph::session::detail::base64UrlDecode("ab+d").has_value());
}

TEST_CASE("an issued token verifies and returns its claims", "[session_auth]") {
    const TokenIssuer issuer{"top-secret"};
    const std::string token = issuer.issue(sampleClaims("alice", {"admin"}));
    REQUIRE_FALSE(token.empty());

    const auto verified = TokenVerifier{"top-secret"}.verify(token, kNow);
    REQUIRE(verified.has_value());
    REQUIRE(verified.value().principal == "alice");
    REQUIRE(verified.value().roles == std::vector<std::string>{"admin"});
}

TEST_CASE("verification rejects the wrong secret", "[session_auth]") {
    const std::string token = TokenIssuer{"top-secret"}.issue(sampleClaims("bob"));
    const auto res = TokenVerifier{"other-secret"}.verify(token, kNow);
    REQUIRE_FALSE(res.has_value());
    REQUIRE(res.error() == AuthError::BadSignature);
}

TEST_CASE("verification rejects a tampered payload", "[session_auth]") {
    std::string token = TokenIssuer{"top-secret"}.issue(sampleClaims("bob"));
    token.front() = (token.front() == 'A') ? 'B' : 'A';  // flip a payload char
    const auto res = TokenVerifier{"top-secret"}.verify(token, kNow);
    REQUIRE_FALSE(res.has_value());
    REQUIRE(res.error() == AuthError::BadSignature);
}

TEST_CASE("verification rejects an expired token", "[session_auth]") {
    const std::string token = TokenIssuer{"top-secret"}.issue(sampleClaims("bob"));
    const auto res = TokenVerifier{"top-secret"}.verify(token, kNow + 120'000);
    REQUIRE_FALSE(res.has_value());
    REQUIRE(res.error() == AuthError::Expired);
}

TEST_CASE("verification rejects a malformed token", "[session_auth]") {
    REQUIRE(TokenVerifier{"top-secret"}.verify("notatoken", kNow).error() == AuthError::Malformed);
}

TEST_CASE("verification rejects a token with more than one '.'", "[session_auth]") {
    REQUIRE(TokenVerifier{"top-secret"}.verify("a.b.c", kNow).error() == AuthError::Malformed);
}

TEST_CASE("verification rejects a signature segment with invalid base64url characters", "[session_auth]") {
    const std::string token = TokenIssuer{"top-secret"}.issue(sampleClaims("bob"));
    const auto dot = token.find('.');
    const std::string corrupted = token.substr(0, dot + 1) + "has space";
    REQUIRE(TokenVerifier{"top-secret"}.verify(corrupted, kNow).error() == AuthError::Malformed);
}

TEST_CASE("verification rejects a payload segment with invalid base64url characters", "[session_auth]") {
    // The MAC is computed over the raw (still-encoded) payload substring, so a
    // hand-crafted payload needs its MAC recomputed to reach past BadSignature
    // and into the payload-decode Malformed branch.
    const std::string secret = "top-secret";
    const std::string payload = "has space";
    const std::string sig = morph::session::detail::base64UrlEncode(hmacSha256(secret, payload));
    const std::string token = payload + "." + sig;
    REQUIRE(TokenVerifier{secret}.verify(token, kNow).error() == AuthError::Malformed);
}

TEST_CASE("hmacSha256 hashes an over-long key down to the block size (RFC 4231 case 6)", "[session_auth][crypto]") {
    // A key longer than the 64-byte HMAC block is first reduced with SHA-256.
    const std::string longKey(131, '\xaa');
    REQUIRE(toHex(hmacSha256(longKey, "Test Using Larger Than Block-Size Key - Hash Key First")) ==
            "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");
}

TEST_CASE("verification rejects a signature of the wrong length", "[session_auth]") {
    // A signature that base64url-decodes cleanly but is not 32 bytes must fail on
    // the constant-time length check rather than the byte comparison.
    const std::string secret = "top-secret";
    const std::string payload = morph::session::detail::base64UrlEncode(std::string_view{"claims"});
    const std::string shortSig = morph::session::detail::base64UrlEncode(std::string_view{"short"});
    const std::string token = payload + "." + shortSig;
    REQUIRE(TokenVerifier{secret}.verify(token, kNow).error() == AuthError::BadSignature);
}

TEST_CASE("verification rejects a correctly-signed payload that is not valid JSON", "[session_auth]") {
    // Reaches past the MAC check (authentic) and the base64url decode (valid
    // bytes) into the claims-parse branch: the decoded payload is not JSON.
    const std::string secret = "top-secret";
    const std::string payload = morph::session::detail::base64UrlEncode(std::string_view{"not-json"});
    const std::string sig = morph::session::detail::base64UrlEncode(hmacSha256(secret, payload));
    const std::string token = payload + "." + sig;
    REQUIRE(TokenVerifier{secret}.verify(token, kNow).error() == AuthError::Malformed);
}

TEST_CASE("SigningAuthorizer authorizes a valid token and exposes its principal", "[session_auth]") {
    const std::string secret = "hmac-key";
    const SigningAuthorizer authz{secret, hmacSha256, fixedClock};
    morph::session::Context ctx;
    ctx.token = TokenIssuer{secret}.issue(sampleClaims("carol"));

    REQUIRE(authz.authorize(ctx, "AccountModel", "Deposit"));
    REQUIRE(authz.authenticate(ctx).value() == "carol");
}

TEST_CASE("SigningAuthorizer denies a request with no token", "[session_auth]") {
    const SigningAuthorizer authz{"hmac-key", hmacSha256, fixedClock};
    const morph::session::Context anon;
    REQUIRE_FALSE(authz.authorize(anon, "AccountModel", "Deposit"));
    REQUIRE_FALSE(authz.authenticate(anon).has_value());
}

TEST_CASE("SigningAuthorizer applies a role policy over a valid token", "[session_auth]") {
    const std::string secret = "hmac-key";
    const auto requiresAdmin = [](const SessionToken& claims, std::string_view, std::string_view) {
        return std::ranges::find(claims.roles, "admin") != claims.roles.end();
    };
    const SigningAuthorizer authz{secret, hmacSha256, fixedClock, requiresAdmin};

    morph::session::Context noRole;
    noRole.token = TokenIssuer{secret}.issue(sampleClaims("carol"));
    REQUIRE_FALSE(authz.authorize(noRole, "AccountModel", "Deposit"));

    morph::session::Context admin;
    admin.token = TokenIssuer{secret}.issue(sampleClaims("dave", {"admin"}));
    REQUIRE(authz.authorize(admin, "AccountModel", "Deposit"));
}

TEST_CASE("SigningAuthorizer with a policy still denies an invalid token before the policy runs", "[session_auth]") {
    const std::string secret = "hmac-key";
    bool policyCalled = false;
    const auto alwaysAllow = [&](const SessionToken&, std::string_view, std::string_view) {
        policyCalled = true;
        return true;
    };
    const SigningAuthorizer authz{secret, hmacSha256, fixedClock, alwaysAllow};

    morph::session::Context noToken;
    REQUIRE_FALSE(authz.authorize(noToken, "AccountModel", "Deposit"));
    REQUIRE_FALSE(policyCalled);

    morph::session::Context wrongSecret;
    wrongSecret.token = TokenIssuer{"other-secret"}.issue(sampleClaims("eve"));
    REQUIRE_FALSE(authz.authorize(wrongSecret, "AccountModel", "Deposit"));
    REQUIRE_FALSE(policyCalled);
}

// The expected values come from Python's hashlib and hmac: one digest over the digests of messages of every length
// from 0 to 200 bytes, and one over the MACs under keys of 0 to 139 bytes. Every position of the padding in its block,
// both sides of each block boundary, and the key length past which a key is hashed first are in there.
TEST_CASE("sha256 and hmacSha256 agree with another implementation at every message and key length",
          "[session_auth][crypto]") {
    std::string digests;
    for (std::size_t length = 0; length <= 200; ++length) {
        std::string message;
        for (std::size_t i = 0; i < length; ++i) {
            message.push_back(static_cast<char>(((i * 7) + length) & 0xFFU));
        }
        digests += morph::session::detail::sha256(message);
    }
    CHECK(toHex(morph::session::detail::sha256(digests)) ==
          "e673d33f6940a6d3856d0d305fd88363ae0ba3b96e2411d8ddd5e0dd443f4525");

    std::string macs;
    for (std::size_t length = 0; length < 140; ++length) {
        std::string key;
        for (std::size_t i = 0; i < length; ++i) {
            key.push_back(static_cast<char>(((i * 3) + 1) & 0xFFU));
        }
        macs += hmacSha256(key, std::string(length, 'm'));
    }
    CHECK(toHex(morph::session::detail::sha256(macs)) ==
          "70568587ddcc5f746b27f1f34505961028873bb2cd6c6703a30677461545a45a");
}

TEST_CASE("Sha256 gives one digest however the message is cut", "[session_auth][crypto]") {
    std::string message;
    for (std::size_t i = 0; i < 150; ++i) {
        message.push_back(static_cast<char>('A' + static_cast<char>(i % 26)));
    }
    std::string const whole = morph::session::detail::sha256(message);
    for (std::size_t first = 0; first <= message.size(); ++first) {
        for (std::size_t const second : {std::size_t{0}, std::size_t{1}, std::size_t{64}}) {
            morph::session::detail::Sha256 hash;
            std::string_view rest{message};
            hash.update(rest.substr(0, first));
            rest.remove_prefix(first);
            hash.update(rest.substr(0, second));
            rest.remove_prefix(std::min(second, rest.size()));
            hash.update(rest);
            auto const digest = hash.finish();
            CHECK(std::string_view{digest.data(), digest.size()} == whole);
        }
    }
}

// Mutation: let HmacSha256Key::mac continue from its own stored state instead of a copy (the second message then
// follows the first).
TEST_CASE("HmacSha256Key answers every message as a fresh key would", "[session_auth][crypto]") {
    for (std::size_t const keyLength : {std::size_t{0}, std::size_t{20}, std::size_t{64}, std::size_t{65}}) {
        std::string const secret(keyLength, 'k');
        morph::session::detail::HmacSha256Key const key{secret};
        for (int round = 0; round < 2; ++round) {
            for (std::string const& message : {std::string{}, std::string{"short"}, std::string(200, 'x')}) {
                auto const mac = key.mac(message);
                CHECK(std::string_view{mac.data(), mac.size()} == hmacSha256(secret, message));
            }
        }
    }
}

// The injector fails the first allocation of at least the given size, so a body that returns made none.
//
// Mutation: copy the message into a padded buffer in Sha256, or build the key pads per message.
TEST_CASE("OomInjector: a MAC under a prepared key allocates nothing", "[session_auth][crypto][oom-injector]") {
    morph::session::detail::HmacSha256Key const key{"top-secret"};
    std::string const message(500, 'm');
    morph::session::detail::Sha256Digest mac{};
    {
        morph::testkit::OomInjector const inject{1};
        mac = key.mac(message);
    }
    CHECK(std::string_view{mac.data(), mac.size()} == hmacSha256("top-secret", message));
}

// The reference MacFunction itself returns a string too long to be stored in place, so calling it would allocate.
//
// Mutation: leave the prepared key out of KeyedMac, or prepare one for every MacFunction (the host's is then not
// asked).
TEST_CASE("OomInjector: the reference MAC is checked from its prepared key, a host's by calling it",
          "[session_auth][crypto][oom-injector]") {
    std::string const signature = hmacSha256("top-secret", "message");
    morph::session::detail::KeyedMac const reference{"top-secret", hmacSha256};
    bool accepted = false;
    {
        morph::testkit::OomInjector const inject{1};
        accepted = reference.verifies("message", signature);
    }
    CHECK(accepted);
    CHECK(reference.sign("message") == signature);

    morph::session::detail::KeyedMac const hosts{"top-secret", [](std::string_view key, std::string_view message) {
                                                     return std::string{key} + "|" + std::string{message};
                                                 }};
    CHECK(hosts.sign("message") == "top-secret|message");
    CHECK(hosts.verifies("message", "top-secret|message"));
    CHECK_FALSE(hosts.verifies("message", signature));
}

// Mutation: call the MacFunction for the reference MAC as for any other, with its message copied for it.
TEST_CASE("OomInjector: verifying a token copies no more of it than the decoded claims",
          "[session_auth][oom-injector]") {
    const TokenVerifier verifier{"top-secret"};
    std::string const token = TokenIssuer{"top-secret"}.issue(sampleClaims(std::string(6000, 'a')));
    std::size_t const payload = token.find('.');
    // Three quarters of the payload is its decoded JSON; a copy of the payload itself is larger than nine tenths.
    std::optional<std::expected<SessionToken, AuthError>> verified;
    {
        morph::testkit::OomInjector const inject{payload * 9 / 10};
        verified = verifier.verify(token, kNow);
    }
    REQUIRE(verified->has_value());
    CHECK(verified->value().principal.size() == 6000);
}

// An injected MacFunction is the host's: one that takes its key from a key store answers differently once the key is
// retired. Keeping an earlier answer, or the claims it admitted, would keep the retired key's tokens alive until they
// expire.
//
// Mutation: keep the claims of a verified token and answer the next call from them.
TEST_CASE("an injected MacFunction judges the token on every call, so a retired key is refused at once",
          "[session_auth]") {
    auto const currentKey = std::make_shared<std::string>("key-1");
    auto const calls = std::make_shared<int>(0);
    morph::session::MacFunction const keyStoreMac = [currentKey, calls](std::string_view /*key*/,
                                                                        std::string_view message) {
        ++*calls;
        return hmacSha256(*currentKey, message);
    };
    morph::session::Context ctx;
    ctx.token = TokenIssuer{"unused", keyStoreMac}.issue(sampleClaims("carol"));
    const SigningAuthorizer authz{"unused", keyStoreMac, fixedClock};

    *calls = 0;
    CHECK(authz.admit(ctx, "AccountModel", "Deposit").allowed);
    CHECK(authz.admit(ctx, "AccountModel", "Deposit").allowed);
    CHECK(*calls == 2);
    *currentKey = "key-2";
    auto const refused = authz.admit(ctx, "AccountModel", "Deposit");
    CHECK_FALSE(refused.allowed);
    CHECK_FALSE(refused.principal.has_value());
}

TEST_CASE("SigningAuthorizer reads the clock and asks the policy on every call for the same token", "[session_auth]") {
    auto const now = std::make_shared<std::int64_t>(kNow);
    auto const asked = std::make_shared<int>(0);
    const SigningAuthorizer authz{
        "hmac-key", hmacSha256, [now] { return *now; },
        [asked](const SessionToken&, std::string_view, std::string_view) { return ++*asked != 2; }};
    morph::session::Context ctx;
    ctx.token = TokenIssuer{"hmac-key"}.issue(sampleClaims("carol"));  // expires at kNow + 60 s

    CHECK(authz.admit(ctx, "AccountModel", "Deposit").allowed);
    CHECK_FALSE(authz.admit(ctx, "AccountModel", "Deposit").allowed);  // the policy's second answer
    *now = kNow + 60'000;
    CHECK(authz.admit(ctx, "AccountModel", "Deposit").allowed);  // the expiry itself is still valid
    *now = kNow + 60'001;
    CHECK_FALSE(authz.admit(ctx, "AccountModel", "Deposit").allowed);
    CHECK(*asked == 3);  // an expired token never reaches the policy
}

TEST_CASE("base64url refuses every byte outside its alphabet", "[session_auth][crypto]") {
    std::string_view const alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    for (int value = 0; value < 256; ++value) {
        INFO("byte " << value);
        char const chr = static_cast<char>(static_cast<unsigned char>(value));
        std::string const text{chr, 'A', 'A', 'A'};
        auto const decoded = morph::session::detail::base64UrlDecode(text);
        CHECK(decoded.has_value() == alphabet.contains(chr));
        if (decoded) {
            CHECK(morph::session::detail::base64UrlEncode(*decoded) == text);
        }
    }
}
