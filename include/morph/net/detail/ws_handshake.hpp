// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <array>
#include <core/Base64.hpp>
#include <cstdint>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "sha1.hpp"

namespace morph::net::detail {

/// @brief The RFC 6455 §1.3 magic GUID appended to a client's key before hashing.
inline constexpr std::string_view kWebSocketGuid = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

/// @brief Computes the `Sec-WebSocket-Accept` value for a given client key.
/// @param clientKey The `Sec-WebSocket-Key` header value sent by the client.
/// @return `base64(sha1(clientKey + kWebSocketGuid))`, per RFC 6455 §1.3.
inline std::string computeAcceptKey(std::string_view clientKey) {
    std::string concatenated{clientKey};
    concatenated += kWebSocketGuid;
    auto digest = sha1Digest(concatenated);
    return ::core::base64::encode(digest.begin(), digest.end());
}

/// @brief Generates a random 16-byte `Sec-WebSocket-Key`, base64-encoded.
/// @return A 24-character base64 string suitable for the `Sec-WebSocket-Key` header.
inline std::string generateClientKey() {
    static thread_local std::mt19937 gen{std::random_device{}()};
    std::uniform_int_distribution<int> dist{0, 255};
    std::array<std::uint8_t, 16> raw{};
    for (auto& b : raw) {
        b = static_cast<std::uint8_t>(dist(gen));
    }
    return ::core::base64::encode(raw.begin(), raw.end());
}

/// @brief The pieces of a `ws://` URL relevant to opening a socket + handshake.
struct ParsedWsUrl {
    /// @brief Hostname or numeric address as the URL and the `Host:` header write it: an IPv6 address in brackets.
    std::string host;
    /// @brief TCP port to connect to.
    std::uint16_t port{0};
    /// @brief HTTP request path (defaults to `/` when the URL has none).
    std::string path;

    /// @brief The host as an address or resolver takes it: `host` without the brackets of an IPv6 address.
    /// @return The name or address to connect to.
    [[nodiscard]] std::string dialHost() const {
        bool const bracketed = host.size() > 2 && host.front() == '[' && host.back() == ']';
        return bracketed ? host.substr(1, host.size() - 2) : host;
    }
};

/// @brief Parses a `ws://host:port[/path]` URL.
/// @param url The URL to parse.
/// @return The parsed host/port/path.
/// @throws std::runtime_error if @p url is `wss://` (unsupported — see `docs/spec/core/backend.md`'s `morph::net`
///         section), does not start with `ws://`, has no explicit port, has an invalid port, or names an IPv6 address
///         without its brackets.
inline ParsedWsUrl parseWsUrl(std::string_view url) {
    constexpr std::string_view kWsScheme = "ws://";
    constexpr std::string_view kWssScheme = "wss://";
    if (url.substr(0, kWssScheme.size()) == kWssScheme) {
        throw std::runtime_error(
            "parseWsUrl: wss:// is not supported by morph::net (plaintext ws:// only; TLS is future work)");
    }
    if (url.substr(0, kWsScheme.size()) != kWsScheme) {
        throw std::runtime_error("parseWsUrl: URL must start with ws://");
    }
    std::string_view rest = url.substr(kWsScheme.size());
    auto slashPos = rest.find('/');
    std::string_view hostPort = (slashPos == std::string_view::npos) ? rest : rest.substr(0, slashPos);
    std::string path = (slashPos == std::string_view::npos) ? "/" : std::string(rest.substr(slashPos));
    auto colonPos = hostPort.rfind(':');
    if (colonPos == std::string_view::npos || colonPos == 0) {
        throw std::runtime_error("parseWsUrl: URL must include an explicit host and port (e.g. ws://host:1234)");
    }
    std::string host{hostPort.substr(0, colonPos)};
    if (host.front() == '[' ? host.back() != ']' || host.size() < 3 : host.find(':') != std::string::npos) {
        throw std::runtime_error("parseWsUrl: an IPv6 address is written in brackets (e.g. ws://[::1]:1234)");
    }
    std::string_view portStr = hostPort.substr(colonPos + 1);
    if (portStr.empty()) {
        throw std::runtime_error("parseWsUrl: invalid port in URL");
    }
    int portVal = 0;
    for (char ch : portStr) {
        if (ch < '0' || ch > '9') {
            throw std::runtime_error("parseWsUrl: invalid port in URL");
        }
        portVal = (portVal * 10) + (ch - '0');
        if (portVal > 65535) {
            throw std::runtime_error("parseWsUrl: port out of range");
        }
    }
    if (portVal == 0) {
        throw std::runtime_error("parseWsUrl: invalid port in URL");
    }
    return ParsedWsUrl{std::move(host), static_cast<std::uint16_t>(portVal), std::move(path)};
}

/// @brief Builds the client's HTTP/1.1 Upgrade request.
/// @param url The target host/port/path.
/// @param key The `Sec-WebSocket-Key` to send (see `generateClientKey`).
/// @return The full request, including the trailing blank-line terminator.
inline std::string buildClientHandshakeRequest(const ParsedWsUrl& url, std::string_view key) {
    std::string req;
    req += "GET " + url.path + " HTTP/1.1\r\n";
    // static_cast<unsigned>: std::to_string has no uint16_t overload, and the
    // promotion GCC would pick trips -Wsign-promo.
    req += "Host: " + url.host + ":" + std::to_string(static_cast<unsigned>(url.port)) + "\r\n";
    req += "Upgrade: websocket\r\n";
    req += "Connection: Upgrade\r\n";
    req += "Sec-WebSocket-Key: " + std::string(key) + "\r\n";
    req += "Sec-WebSocket-Version: 13\r\n";
    req += "\r\n";
    return req;
}

/// @brief Builds the server's HTTP/1.1 101 Switching Protocols response.
/// @param clientKey The `Sec-WebSocket-Key` value the client sent.
/// @return The full response, including the trailing blank-line terminator.
inline std::string buildServerHandshakeResponse(std::string_view clientKey) {
    std::string resp;
    resp += "HTTP/1.1 101 Switching Protocols\r\n";
    resp += "Upgrade: websocket\r\n";
    resp += "Connection: Upgrade\r\n";
    resp += "Sec-WebSocket-Accept: " + computeAcceptKey(clientKey) + "\r\n";
    resp += "\r\n";
    return resp;
}

namespace ws_handshake_impl {

inline std::string toLowerAscii(std::string_view s) {
    std::string out{s};
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return out;
}

inline std::vector<std::string_view> splitLines(std::string_view raw) {
    std::vector<std::string_view> lines;
    std::size_t start = 0;
    while (start < raw.size()) {
        auto pos = raw.find("\r\n", start);
        if (pos == std::string_view::npos) {
            lines.push_back(raw.substr(start));
            break;
        }
        lines.push_back(raw.substr(start, pos - start));
        start = pos + 2;
    }
    return lines;
}

/// A header value without the optional whitespace (spaces and tabs) RFC 7230 §3.2 allows on either side of it.
inline std::string_view trimOptionalWhitespace(std::string_view text) {
    auto const blank = [](char letter) { return letter == ' ' || letter == '\t'; };
    while (!text.empty() && blank(text.front())) {
        text.remove_prefix(1);
    }
    while (!text.empty() && blank(text.back())) {
        text.remove_suffix(1);
    }
    return text;
}

/// Whether a comma-separated header value lists @p token, compared without regard to case.
inline bool listsToken(std::string_view value, std::string_view token) {
    while (true) {
        auto const comma = value.find(',');
        if (toLowerAscii(trimOptionalWhitespace(value.substr(0, comma))) == token) {
            return true;
        }
        if (comma == std::string_view::npos) {
            return false;
        }
        value.remove_prefix(comma + 1);
    }
}

}  // namespace ws_handshake_impl

/// @brief The pieces of a client handshake request relevant to completing it.
struct ClientHandshakeRequest {
    /// @brief The `Sec-WebSocket-Key` header value.
    std::string key;
    /// @brief The request-line path (e.g. `/`).
    std::string path;
};

/// @brief Parses a client's HTTP/1.1 Upgrade request (header block only, no
///        trailing blank line).
/// @param headerBlock The request's header lines, joined by `\r\n`, with no
///                     trailing `\r\n\r\n` (see `readHeaderBlockAsync`).
/// @return The extracted key and path.
/// @throws std::runtime_error if the request line is not a `GET`, the
///         `Sec-WebSocket-Key` header is missing, or no `Upgrade` header
///         names `websocket` (RFC 6455 §4.2.1).
inline ClientHandshakeRequest parseClientHandshakeRequest(std::string_view headerBlock) {
    auto lines = ws_handshake_impl::splitLines(headerBlock);
    if (lines.empty()) {
        throw std::runtime_error("parseClientHandshakeRequest: empty request");
    }
    std::string_view requestLine = lines.front();
    if (requestLine.substr(0, 4) != "GET ") {
        throw std::runtime_error("parseClientHandshakeRequest: expected a GET request line");
    }
    std::size_t const pathStart = 4;
    std::size_t const pathEnd = requestLine.find(' ', pathStart);
    if (pathEnd == std::string_view::npos) {
        throw std::runtime_error("parseClientHandshakeRequest: malformed request line");
    }
    std::string path{requestLine.substr(pathStart, pathEnd - pathStart)};

    std::string key;
    bool hasUpgrade = false;
    for (std::size_t i = 1; i < lines.size(); ++i) {
        std::string_view line = lines[i];
        auto colon = line.find(':');
        if (colon == std::string_view::npos) {
            continue;
        }
        std::string name = ws_handshake_impl::toLowerAscii(line.substr(0, colon));
        std::string_view const value = ws_handshake_impl::trimOptionalWhitespace(line.substr(colon + 1));
        if (name == "sec-websocket-key") {
            key = std::string(value);
        } else if (name == "upgrade" && ws_handshake_impl::listsToken(value, "websocket")) {
            hasUpgrade = true;
        }
    }
    if (key.empty()) {
        throw std::runtime_error("parseClientHandshakeRequest: missing Sec-WebSocket-Key header");
    }
    if (!hasUpgrade) {
        throw std::runtime_error("parseClientHandshakeRequest: missing Upgrade header naming websocket");
    }
    return ClientHandshakeRequest{std::move(key), std::move(path)};
}

/// @brief Verifies the server's HTTP/1.1 101 response against the key the
///        client sent.
/// @param headerBlock The response's header lines, joined by `\r\n`, with no
///                     trailing `\r\n\r\n` (see `readHeaderBlockAsync`).
/// @param clientKey   The `Sec-WebSocket-Key` this client sent in its request.
/// @throws std::runtime_error if the status line is not `101`, or
///         `Sec-WebSocket-Accept` does not match `computeAcceptKey(clientKey)`.
inline void verifyServerHandshakeResponse(std::string_view headerBlock, std::string_view clientKey) {
    auto lines = ws_handshake_impl::splitLines(headerBlock);
    if (lines.empty()) {
        throw std::runtime_error("verifyServerHandshakeResponse: empty response");
    }
    std::string_view statusLine = lines.front();
    if (statusLine.find(" 101 ") == std::string_view::npos) {
        throw std::runtime_error("verifyServerHandshakeResponse: server did not return 101 Switching Protocols: " +
                                 std::string(statusLine));
    }
    std::string accept;
    for (std::size_t i = 1; i < lines.size(); ++i) {
        std::string_view line = lines[i];
        auto colon = line.find(':');
        if (colon == std::string_view::npos) {
            continue;
        }
        std::string name = ws_handshake_impl::toLowerAscii(line.substr(0, colon));
        if (name == "sec-websocket-accept") {
            accept = std::string(ws_handshake_impl::trimOptionalWhitespace(line.substr(colon + 1)));
        }
    }
    std::string expected = computeAcceptKey(clientKey);
    if (accept != expected) {
        throw std::runtime_error("verifyServerHandshakeResponse: Sec-WebSocket-Accept mismatch");
    }
}

/// @brief The result of reading an HTTP header block up through `\r\n\r\n`.
struct HandshakeReadResult {
    /// @brief Header lines, joined by `\r\n`, **not** including the final `\r\n\r\n`.
    std::string header;
    /// @brief Any bytes read past the header terminator (belong to the first
    ///        WebSocket frame(s), if the peer pipelined them with the handshake).
    std::string leftover;
};

}  // namespace morph::net::detail
