// SPDX-License-Identifier: Apache-2.0
//
// A blocking POSIX socket and the blocking WebSocket handshake over it: the peer the net tests drive by hand, to send
// what the library's own client and server never would (malformed frames, oversized or stalled handshakes, resets).
// The library itself runs on core::net's sockets and listener; nothing here is part of it.

#pragma once
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <morph/net/detail/ws_handshake.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

#ifdef __APPLE__
#include <signal.h>
#endif

#ifndef MSG_NOSIGNAL
// macOS has no MSG_NOSIGNAL; SO_NOSIGPIPE, set per socket below, does the same there.
#define MSG_NOSIGNAL 0
#endif

namespace morph::net::testing {

/// How a `pollUntil()` wait ended.
enum class PollOutcome : std::uint8_t {
    kReady,     ///< `poll()` reported the descriptor (readiness, hang-up or error bits alike).
    kTimedOut,  ///< The deadline passed first.
    kFailed,    ///< `poll()` failed with something other than `EINTR`; see `PollResult::error`.
};

/// The result of a `pollUntil()` wait.
struct PollResult {
    PollOutcome outcome = PollOutcome::kTimedOut;
    /// The `errno` of the failing `poll()` when `outcome` is `kFailed`; `0` otherwise.
    int error = 0;
};

/// Waits for @p events on @p descriptor until @p deadline, with one budget for the whole wait.
///
/// An `EINTR` neither ends the wait nor re-arms the full timeout: what is left of the budget is recomputed, so a host
/// delivering signals steadily cannot stretch the wait past @p deadline. The per-call timeout is clamped to the `int`
/// milliseconds `poll()` takes. Reports rather than throws, so each caller keeps its own policy.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a descriptor and an event mask, named apart.
inline PollResult pollUntil(int descriptor, short events, std::chrono::steady_clock::time_point deadline) {
    pollfd pfd{};
    pfd.fd = descriptor;
    pfd.events = events;
    for (;;) {
        // Rounded up: truncating would wake poll() up to a millisecond early and report a timeout early.
        auto const remaining =
            std::chrono::ceil<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
        if (remaining.count() <= 0) {
            return {.outcome = PollOutcome::kTimedOut};
        }
        auto const waitMs = static_cast<int>(
            std::min<std::chrono::milliseconds::rep>(remaining.count(), std::numeric_limits<int>::max()));
        int const ready = ::poll(&pfd, 1, waitMs);
        if (ready > 0) {
            return {.outcome = PollOutcome::kReady};
        }
        if (ready < 0) {
            int const err = errno;
            if (err != EINTR) {
                return {.outcome = PollOutcome::kFailed, .error = err};
            }
        }
    }
}

/// A move-only, blocking POSIX TCP socket.
class TcpSocket {
public:
    TcpSocket() = default;

    /// Adopts an open descriptor, suppresses SIGPIPE on it and makes it **blocking**. `recvSome()` and `sendAll()`
    /// treat `EAGAIN` as fatal, and macOS/BSD hand back a non-blocking listener's `O_NONBLOCK` on what `accept(2)`
    /// returns, so every adopted descriptor is reset here.
    explicit TcpSocket(int rawFd) : _fd{rawFd} {
        applyNoSigPipe(rawFd);
        clearNonBlocking(rawFd);
    }

    TcpSocket(const TcpSocket&) = delete;
    TcpSocket& operator=(const TcpSocket&) = delete;
    TcpSocket(TcpSocket&& other) noexcept : _fd{other._fd} { other._fd = -1; }
    TcpSocket& operator=(TcpSocket&& other) noexcept {
        if (this != &other) {
            closeNow();
            _fd = other._fd;
            other._fd = -1;
        }
        return *this;
    }
    ~TcpSocket() { closeNow(); }

    /// Connects to `host:port`, with one deadline of @p timeout across every resolved address.
    /// @throws std::runtime_error on resolution failure, connect failure or timeout.
    static TcpSocket connect(const std::string& host, std::uint16_t port, std::chrono::milliseconds timeout) {
        addrinfo hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* resolved = nullptr;
        // Widened: std::to_string has no uint16_t overload, and the promotion GCC picks trips -Wsign-promo.
        std::string const portStr = std::to_string(static_cast<unsigned>(port));
        int const rc = ::getaddrinfo(host.c_str(), portStr.c_str(), &hints, &resolved);
        if (rc != 0 || resolved == nullptr) {
            // `rc` is an `EAI_*` code, not an `errno`, so it is named by gai_strerror, whose strings are constants.
            throw std::runtime_error("TcpSocket::connect: getaddrinfo failed for " + host + ": " + ::gai_strerror(rc));
        }
        std::unique_ptr<addrinfo, decltype(&::freeaddrinfo)> const guard{resolved, &::freeaddrinfo};

        // One deadline for the call: "localhost" resolves to two candidates, and a timeout per candidate would
        // double the bound.
        auto const deadline = std::chrono::steady_clock::now() + timeout;
        for (addrinfo const* rp = resolved; rp != nullptr; rp = rp->ai_next) {
            int const fd = ::socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
            if (fd < 0) {
                continue;
            }
            int const flags = ::fcntl(fd, F_GETFL, 0);
            ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
            int const connectRc = ::connect(fd, rp->ai_addr, rp->ai_addrlen);
            if (connectRc == 0) {
                ::fcntl(fd, F_SETFL, flags);
                return TcpSocket{fd};
            }
            if (errno != EINPROGRESS || pollUntil(fd, POLLOUT, deadline).outcome != PollOutcome::kReady) {
                ::close(fd);
                continue;
            }
            int soErr = 0;
            socklen_t soErrLen = sizeof(soErr);
            // Checked: a failing getsockopt leaves `soErr` at 0, which would pass a broken socket as connected.
            if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &soErr, &soErrLen) != 0 || soErr != 0) {
                ::close(fd);
                continue;
            }
            ::fcntl(fd, F_SETFL, flags);
            return TcpSocket{fd};
        }
        throw std::runtime_error("TcpSocket::connect: could not connect to " + host + ":" + portStr);
    }

    /// A listening socket bound to `127.0.0.1:port`; port `0` lets the OS choose.
    /// @throws std::runtime_error on socket/bind/listen failure.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a port and a backlog, each named at the call.
    static TcpSocket listen(std::uint16_t port, int backlog = 64) {
        int const fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) {
            throw std::runtime_error("TcpSocket::listen: socket() failed: " + errnoMessage(errno));
        }
        int const reuse = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port);
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the sockets API takes a `sockaddr*`.
        if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            int const err = errno;
            ::close(fd);
            throw std::runtime_error("TcpSocket::listen: bind() failed: " + errnoMessage(err));
        }
        if (::listen(fd, backlog) != 0) {
            int const err = errno;
            ::close(fd);
            throw std::runtime_error("TcpSocket::listen: listen() failed: " + errnoMessage(err));
        }
        return TcpSocket{fd};
    }

    /// The local port this socket is bound to, or `0` if it is empty.
    [[nodiscard]] std::uint16_t boundPort() const {
        if (_fd < 0) {
            return 0;
        }
        sockaddr_in addr{};
        socklen_t len = sizeof(addr);
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the sockets API takes a `sockaddr*`.
        ::getsockname(_fd, reinterpret_cast<sockaddr*>(&addr), &len);
        return ntohs(addr.sin_port);
    }

    /// Blocks until a client connects. `EINTR` is retried, so a signal the host delivers does not end the wait; every
    /// other error throws. Nothing portable interrupts it: a wait that must be able to stop uses `setNonBlocking()`,
    /// a readiness wait and `tryAccept()`.
    /// @throws std::runtime_error if `::accept` fails.
    // NOLINTNEXTLINE(readability-make-member-function-const): accepting changes the socket's state.
    TcpSocket accept() {
        for (;;) {
            int const clientFd = ::accept(_fd, nullptr, nullptr);
            if (clientFd >= 0) {
                return TcpSocket{clientFd};
            }
            if (errno == EINTR) {
                continue;
            }
            throw std::runtime_error("TcpSocket::accept: " + errnoMessage(errno));
        }
    }

    /// Puts this socket into non-blocking mode.
    /// @return Whether the flag was applied; `false` on an empty socket or an `fcntl` failure.
    // NOLINTNEXTLINE(readability-make-member-function-const): it changes the open file description this object owns.
    [[nodiscard]] bool setNonBlocking() noexcept {
        if (_fd < 0) {
            return false;
        }
        int const flags = ::fcntl(_fd, F_GETFL, 0);
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
        return flags >= 0 && ::fcntl(_fd, F_SETFL, flags | O_NONBLOCK) == 0;
    }

    /// `accept()` for a non-blocking listener. The connection it yields is blocking, through the adopting constructor.
    /// @return The connection, or `std::nullopt` when none was pending.
    /// @throws std::runtime_error if `::accept` fails for any other reason.
    // NOLINTNEXTLINE(readability-make-member-function-const): accepting changes the socket's state.
    std::optional<TcpSocket> tryAccept() {
        for (;;) {
            int const clientFd = ::accept(_fd, nullptr, nullptr);
            if (clientFd >= 0) {
                return TcpSocket{clientFd};
            }
            int const err = errno;
            if (err == EINTR) {
                continue;
            }
            if (wouldBlock(err)) {
                return std::nullopt;
            }
            throw std::runtime_error("TcpSocket::tryAccept: " + errnoMessage(err));
        }
    }

    /// Reads up to @p len bytes into @p buf. `EINTR` is retried; a peer's reset reads as an orderly close.
    /// @return The bytes read; `0` when the peer closed or `shutdownBoth()` woke the call.
    /// @throws std::runtime_error on any other socket error.
    // NOLINTNEXTLINE(readability-make-member-function-const): reading changes the socket's state.
    std::size_t recvSome(char* buf, std::size_t len) {
        for (;;) {
            ssize_t const n = ::recv(_fd, buf, len, 0);
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                if (errno == ECONNRESET) {
                    return 0;
                }
                throw std::runtime_error("TcpSocket::recvSome: " + errnoMessage(errno));
            }
            return static_cast<std::size_t>(n);
        }
    }

    /// Writes all @p len bytes of @p data, looping over partial writes and `EINTR`.
    /// @throws std::runtime_error on a socket error.
    // NOLINTNEXTLINE(readability-make-member-function-const): writing changes the socket's state.
    void sendAll(const char* data, std::size_t len) {
        std::size_t sent = 0;
        while (sent < len) {
            // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic): `sent < len` bounds the offset.
            ssize_t const n = ::send(_fd, data + sent, len - sent, MSG_NOSIGNAL);
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                throw std::runtime_error("TcpSocket::sendAll: " + errnoMessage(errno));
            }
            sent += static_cast<std::size_t>(n);
        }
    }

    /// Bounds how long one `::recv` inside `recvSome()` may block; a timed-out receive throws. Zero disables it.
    /// @return Whether the option was applied.
    [[nodiscard]] bool setRecvTimeout(std::chrono::milliseconds timeout) const noexcept {
        // Assigned without casts: `milliseconds::rep` and `timeval`'s members are both `long` here, and GCC rejects
        // the identity cast under -Werror=useless-cast.
        timeval timeoutVal{};
        timeoutVal.tv_sec = timeout.count() / 1000;
        timeoutVal.tv_usec = (timeout.count() % 1000) * 1000;
        return ::setsockopt(_fd, SOL_SOCKET, SO_RCVTIMEO, &timeoutVal, sizeof(timeoutVal)) == 0;
    }

    /// Shuts down both directions of a connected socket, waking a `recvSome`/`sendAll` parked on another thread.
    // NOLINTNEXTLINE(readability-make-member-function-const): shutting down changes the socket's state.
    void shutdownBoth() noexcept {
        if (_fd >= 0) {
            ::shutdown(_fd, SHUT_RDWR);
        }
    }

    /// The descriptor, `-1` if empty.
    [[nodiscard]] int nativeHandle() const noexcept { return _fd; }

    /// Gives up the descriptor without closing it; the socket is empty afterwards.
    [[nodiscard]] int release() noexcept { return std::exchange(_fd, -1); }

    /// Whether this socket owns an open descriptor.
    [[nodiscard]] bool valid() const noexcept { return _fd >= 0; }

private:
    // Not std::strerror: sockets here are driven from several threads at once, and strerror may share one buffer.
    static std::string errnoMessage(int err) { return std::system_category().message(err); }

    // Two statements, not `err == EAGAIN || err == EWOULDBLOCK`, so -Wlogical-op does not flag equal operands where
    // the two macros are one value.
    static bool wouldBlock(int err) noexcept {
        if (err == EAGAIN) {
            return true;
        }
        return err == EWOULDBLOCK;
    }

    static void clearNonBlocking(int rawFd) noexcept {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
        int const flags = ::fcntl(rawFd, F_GETFL, 0);
        if (flags < 0 || (flags & O_NONBLOCK) == 0) {
            return;
        }
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
        static_cast<void>(::fcntl(rawFd, F_SETFL, flags & ~O_NONBLOCK));
    }

    static void applyNoSigPipe(int fd) {
#ifdef SO_NOSIGPIPE
        int const one = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#else
        (void)fd;
#endif
    }

    void closeNow() noexcept {
        if (_fd >= 0) {
            ::close(_fd);
            _fd = -1;
        }
    }

    int _fd{-1};
};

/// Blocks until @p socket is readable or @p deadline passes.
/// @throws std::runtime_error once @p deadline passes, or on a `poll()` error other than `EINTR`.
inline void waitReadableUntil(const TcpSocket& socket, std::chrono::steady_clock::time_point deadline) {
    auto const result = pollUntil(socket.nativeHandle(), POLLIN, deadline);
    if (result.outcome == PollOutcome::kTimedOut) {
        throw std::runtime_error("readHttpHeaderBlock: handshake timed out");
    }
    if (result.outcome == PollOutcome::kFailed) {
        throw std::runtime_error("readHttpHeaderBlock: poll failed: " + std::system_category().message(result.error));
    }
}

/// Reads from @p socket up to the `\r\n\r\n` header terminator.
///
/// @p timeout bounds the whole read, through one deadline polled before each `recvSome`; zero disables it.
/// `SO_RCVTIMEO` would restart on every read, so a peer trickling a byte at a time could stretch it. The header is
/// capped at 64 KiB, checked before each read, so the true bound is 64 KiB rounded up to the next read chunk.
/// @return The header and any bytes read past the terminator.
/// @throws std::runtime_error if the peer closes first, the cap is passed, or @p timeout elapses.
inline ::morph::net::detail::HandshakeReadResult readHttpHeaderBlock(
    TcpSocket& socket, std::chrono::milliseconds timeout = std::chrono::milliseconds{0}) {
    std::string buf;
    char chunk[4096];
    bool const bounded = timeout.count() > 0;
    auto const deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        auto pos = buf.find("\r\n\r\n");
        if (pos != std::string::npos) {
            return {.header = buf.substr(0, pos), .leftover = buf.substr(pos + 4)};
        }
        if (buf.size() > std::size_t{64} * 1024) {
            throw std::runtime_error("readHttpHeaderBlock: header exceeds maximum size (64 KiB)");
        }
        if (bounded) {
            waitReadableUntil(socket, deadline);
        }
        std::size_t const got = socket.recvSome(chunk, sizeof(chunk));
        if (got == 0) {
            throw std::runtime_error("readHttpHeaderBlock: peer closed connection during handshake");
        }
        buf.append(chunk, got);
    }
}

/// The client side of the WebSocket handshake over a connected @p socket.
/// @return Bytes read past the response header, to feed a `WsFrameReader` before reading further.
/// @throws std::runtime_error if the response is not a 101 with a matching `Sec-WebSocket-Accept`.
inline std::string performClientHandshake(TcpSocket& socket, const ::morph::net::detail::ParsedWsUrl& url) {
    std::string const key = ::morph::net::detail::generateClientKey();
    std::string const request = ::morph::net::detail::buildClientHandshakeRequest(url, key);
    socket.sendAll(request.data(), request.size());
    auto const result = readHttpHeaderBlock(socket);
    ::morph::net::detail::verifyServerHandshakeResponse(result.header, key);
    return result.leftover;
}

/// The server side of the WebSocket handshake over a freshly accepted @p socket.
/// @param handshakeTimeout Bound on the whole request read; see `readHttpHeaderBlock`. Zero disables it.
/// @return Bytes read past the request header, to feed a `WsFrameReader` before reading further.
/// @throws std::runtime_error if the request is malformed, or @p handshakeTimeout elapses first.
inline std::string performServerHandshake(TcpSocket& socket,
                                          std::chrono::milliseconds handshakeTimeout = std::chrono::milliseconds{0}) {
    auto const result = readHttpHeaderBlock(socket, handshakeTimeout);
    auto const request = ::morph::net::detail::parseClientHandshakeRequest(result.header);
    std::string const response = ::morph::net::detail::buildServerHandshakeResponse(request.key);
    socket.sendAll(response.data(), response.size());
    return result.leftover;
}

}  // namespace morph::net::testing
