// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <unistd.h>  // getentropy

#ifdef __APPLE__
#include <sys/random.h>  // getentropy, on macOS
#endif

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "../../attributes.hpp"
#include "../../core/wire.hpp"

namespace morph::net::detail {

/// @brief RFC 6455 §5.2 frame opcodes this reference implementation understands.
enum class WsOpcode : std::uint8_t {
    kContinuation = 0x0,
    kText = 0x1,
    kBinary = 0x2,
    kClose = 0x8,
    kPing = 0x9,
    kPong = 0xA,
};

/// @brief One decoded (unfragmented) WebSocket frame.
struct WsFrame {
    /// @brief The frame's opcode.
    WsOpcode opcode{WsOpcode::kText};
    /// @brief The frame's (already-unmasked, if it was masked) payload bytes.
    std::string payload;
};

namespace ws_frame_impl {
/// @brief Draws one frame's mask key from the operating system's cryptographic
///        generator.
///
/// RFC 6455 §5.3 requires a key a peer cannot predict from the keys it has
/// already seen. A general-purpose generator fails that: `std::mt19937` is
/// reconstructible from 624 observed outputs. `getentropy` reads the kernel's
/// own generator, so there is no state in this process to recover.
///
/// Four bytes per call, with nothing held back for the next frame. A buffer of
/// several keys would be process state: `fork()` copies it, and parent and
/// child would then mask with the same keys.
/// @return The four key bytes, in wire order.
/// @throws std::runtime_error if the system has no entropy to give; a frame is
///         never masked with a guessable key instead.
inline std::array<std::uint8_t, 4> randomMaskKey() {
    std::array<std::uint8_t, 4> key{};
    if (::getentropy(key.data(), key.size()) != 0) {
        throw std::runtime_error("encodeWsFrame: the system could not supply a mask key");
    }
    return key;
}

/// @brief XORs @p bytes with @p key repeated over them (RFC 6455 §5.3): masks a
///        payload, or unmasks one.
///
/// Eight bytes at a time, with the key repeated twice: every word starts at a
/// multiple of eight, so its bytes line up with the key's. The tail, shorter
/// than a word, is XORed as the front of one.
/// @param bytes The whole payload: the key's first byte falls on its first byte.
/// @param key   The frame's mask key, in wire order.
inline void applyMask(std::span<char> bytes, std::array<std::uint8_t, 4> const& key) {
    std::array<std::uint8_t, 8> doubled{};
    std::ranges::copy(key, std::ranges::copy(key, doubled.begin()).out);
    auto const wideKey = std::bit_cast<std::uint64_t>(doubled);
    std::uint64_t word = 0;
    while (bytes.size() >= sizeof word) {
        std::memcpy(&word, bytes.data(), sizeof word);
        word ^= wideKey;
        std::memcpy(bytes.data(), &word, sizeof word);
        bytes = bytes.subspan(sizeof word);
    }
    std::memcpy(&word, bytes.data(), bytes.size());
    word ^= wideKey;
    std::memcpy(bytes.data(), &word, bytes.size());
}

/// @brief The longest frame header: two fixed bytes, a 64-bit length, a mask key.
inline constexpr std::size_t kMaxFrameHeader = 14;

/// @brief RFC 6455 §7.4.1 status codes a Close frame is allowed to carry.
/// 1004, 1005, 1006 and 1015 are explicitly reserved and MUST NOT appear on
/// the wire. 1000-1003 and 1007-1014 are assigned in the IANA WebSocket Close
/// Code Number Registry (1012 Service Restart, 1013 Try Again Later and 1014
/// Bad Gateway were registered after RFC 6455 shipped, and a proxy in front of
/// a real server does send them -- rejecting them would drop a legitimate
/// peer). 1015-2999 is unassigned registry space no endpoint may invent a code
/// in; 3000-4999 is reserved for libraries/frameworks and private use.
inline bool isValidCloseCode(std::uint16_t code) {
    if (code >= 1000 && code <= 1003) {
        return true;
    }
    if (code >= 1007 && code <= 1014) {
        return true;
    }
    return code >= 3000 && code <= 4999;
}

/// @brief Incremental UTF-8 validator for RFC 6455 §5.6's requirement that a
/// text message's payload be valid UTF-8 -- checked here because a multi-byte
/// sequence can straddle a fragment boundary, so validating each fragment in
/// isolation would reject legal input.
class Utf8Validator {
public:
    /// @return `false` as soon as a byte cannot extend valid UTF-8; once it
    ///         returns `false` the validator must not be fed further.
    bool feed(std::string_view data) {
        while (!data.empty()) {
            if (_remaining == 0) {
                data = skipAscii(data);
                if (data.empty()) {
                    break;
                }
            }
            auto const currentByte = static_cast<unsigned char>(data.front());
            data.remove_prefix(1);
            if (!(_remaining == 0 ? startSequence(currentByte) : continueSequence(currentByte))) {
                return false;
            }
        }
        return true;
    }

    /// @return `true` if no multi-byte sequence was left dangling -- call at
    ///         the end of a (possibly reassembled) text message.
    [[nodiscard]] bool complete() const { return _remaining == 0; }

private:
    /// @brief The part of @p data from its first byte that is not ASCII;
    ///        empty when every byte is ASCII.
    ///
    /// Eight bytes at a time: an envelope is JSON, almost all ASCII, and a
    /// byte-at-a-time walk over it is most of what validation costs.
    static std::string_view skipAscii(std::string_view data) {
        constexpr std::uint64_t kHighBits = 0x8080808080808080ULL;
        std::uint64_t word = 0;
        while (data.size() >= sizeof word) {
            std::memcpy(&word, data.data(), sizeof word);
            if ((word & kHighBits) != 0) {
                break;
            }
            data.remove_prefix(sizeof word);
        }
        while (!data.empty() && static_cast<unsigned char>(data.front()) < 0x80U) {
            data.remove_prefix(1);
        }
        return data;
    }

    /// @brief Consumes a byte that starts a new (possibly single-byte) sequence.
    bool startSequence(unsigned char currentByte) {
        if (currentByte < 0x80) {
            return true;
        }
        if ((currentByte & 0xE0U) == 0xC0U) {
            if (currentByte < 0xC2U) {
                return false;  // overlong 2-byte lead (0xC0/0xC1)
            }
            _remaining = 1;
            _codepoint = currentByte & 0x1FU;
            _minCodepoint = 0x80;
            return true;
        }
        if ((currentByte & 0xF0U) == 0xE0U) {
            _remaining = 2;
            _codepoint = currentByte & 0x0FU;
            _minCodepoint = 0x800;
            return true;
        }
        if ((currentByte & 0xF8U) == 0xF0U) {
            if (currentByte > 0xF4U) {
                return false;  // beyond the U+10FFFF range
            }
            _remaining = 3;
            _codepoint = currentByte & 0x07U;
            _minCodepoint = 0x10000;
            return true;
        }
        return false;  // stray continuation byte or 0xF8-0xFF
    }

    /// @brief Consumes a byte expected to continue a sequence `startSequence` began.
    bool continueSequence(unsigned char currentByte) {
        if ((currentByte & 0xC0U) != 0x80U) {
            return false;  // expected a continuation byte
        }
        _codepoint = (_codepoint << 6) | (currentByte & 0x3FU);
        if (--_remaining != 0) {
            return true;
        }
        return _codepoint >= _minCodepoint && _codepoint <= 0x10FFFFU &&
               (_codepoint < 0xD800U || _codepoint > 0xDFFFU);  // overlong, out of range, or a surrogate half
    }

    unsigned _remaining{0};
    std::uint32_t _codepoint{0};
    std::uint32_t _minCodepoint{0};
};
}  // namespace ws_frame_impl

/// @brief Encodes one complete (unfragmented, `FIN=1`) WebSocket frame.
/// @param opcode  Frame opcode.
/// @param payload Payload bytes.
/// @param mask    `true` to mask the frame (required for client-to-server
///                frames per RFC 6455 §5.1); `false` for server-to-client frames.
/// @return The wire bytes of the frame, ready to send on the socket.
/// @throws std::runtime_error if @p mask is set and no mask key can be drawn.
inline std::string encodeWsFrame(WsOpcode opcode, std::string_view payload, bool mask) {
    std::string out;
    out.reserve(ws_frame_impl::kMaxFrameHeader + payload.size());
    out.push_back(static_cast<char>(0x80u | static_cast<std::uint8_t>(opcode)));  // FIN=1, opcode
    std::uint64_t const len = payload.size();
    std::uint8_t const maskBit = mask ? 0x80u : 0x00u;
    if (len <= 125) {
        out.push_back(static_cast<char>(maskBit | static_cast<std::uint8_t>(len)));
    } else if (len <= 0xFFFFu) {
        out.push_back(static_cast<char>(maskBit | 126u));
        out.push_back(static_cast<char>((len >> 8) & 0xFFu));
        out.push_back(static_cast<char>(len & 0xFFu));
    } else {
        out.push_back(static_cast<char>(maskBit | 127u));
        for (int shift = 56; shift >= 0; shift -= 8) {
            out.push_back(static_cast<char>((len >> shift) & 0xFFu));
        }
    }
    if (mask) {
        auto const key = ws_frame_impl::randomMaskKey();
        for (auto b : key) {
            out.push_back(static_cast<char>(b));
        }
        std::size_t const start = out.size();
        out.append(payload);
        ws_frame_impl::applyMask(std::span<char>{out}.subspan(start), key);
    } else {
        out.append(payload);
    }
    return out;
}

/// @brief Streaming WebSocket message decoder over a byte buffer fed incrementally.
///
/// `encodeWsFrame` never fragments what *this* implementation sends — the
/// 64-bit extended-length field covers up to `wire::kMaxEnvelopeBytes`, so one
/// `wire::Envelope` always goes out as a single frame. Incoming traffic is a
/// different matter: a peer fragments according to *its* outgoing frame size,
/// and Qt's `QWebSocket` defaults that to 512 KiB. `tryExtractFrame` therefore
/// reassembles continuation frames and hands back only completed messages.
class WsFrameReader {
public:
    /// @param expectMasked RFC 6455 §5.1: a server MUST reject an unmasked
    ///        frame from a client, and a client MUST reject a masked frame
    ///        from a server. Pass `true` for a reader consuming client-to-
    ///        server traffic (i.e. inside a server), `false` for one
    ///        consuming server-to-client traffic (i.e. inside a client).
    explicit WsFrameReader(bool expectMasked) : _expectMasked(expectMasked) {}

    /// @brief Appends newly received bytes to the internal buffer.
    ///
    /// First drops what the messages already extracted took up. Doing it here
    /// and not per extracted frame moves the unread bytes at most once per
    /// read, however many frames that read delivered.
    /// @param data Bytes read from the socket.
    void feed(std::string_view data) {
        _buf.erase(0, _head);
        _head = 0;
        _buf.append(data);
    }

    /// @brief The bytes fed and not yet extracted: a partial frame, or frames
    ///        still to be asked for.
    /// @return A view into the reader, valid until the next `feed`.
    [[nodiscard]] std::string_view unread() const MORPH_LIFETIMEBOUND { return std::string_view{_buf}.substr(_head); }

    /// @brief Attempts to extract one complete *message* from the buffered bytes.
    ///
    /// Reassembles fragmented messages (RFC 6455 §5.4): a data message may
    /// arrive as an unfinished text/binary frame followed by continuation
    /// frames, with the last carrying FIN. Fragments are accumulated and only
    /// the completed message is returned, carrying the opcode of its first
    /// frame. This is not an exotic case — a peer fragments whenever a message
    /// exceeds its outgoing frame size, and Qt's `QWebSocket` defaults that to
    /// 512 KiB, so rejecting fragments broke interop with the transport this
    /// project ships for every payload past that size.
    ///
    /// Control frames (close/ping/pong) may be interleaved between the
    /// fragments of a data message and are returned as they arrive, without
    /// disturbing the reassembly in progress. Per the RFC they may not
    /// themselves be fragmented.
    ///
    /// @return The completed message if enough bytes are buffered, `std::nullopt`
    ///         otherwise.
    /// @throws std::runtime_error on a protocol violation (a continuation with
    ///         no message in progress, a new data frame interrupting one, a
    ///         fragmented control frame) or a payload — single frame or
    ///         reassembled total — larger than `wire::kMaxEnvelopeBytes`.
    std::optional<WsFrame> tryExtractFrame() {
        for (;;) {
            auto frame = tryExtractRawFrame();
            if (!frame) {
                return std::nullopt;
            }
            if (isControlOpcode(frame->opcode)) {
                return handleControlFrame(*frame);
            }
            if (frame->opcode == WsOpcode::kContinuation) {
                if (auto completed = handleContinuationFrame(*frame)) {
                    return completed;
                }
                continue;  // more fragments to come; keep draining the buffer
            }
            if (auto completed = handleDataFrame(*frame)) {
                return completed;
            }
            // else: `frame` started a fragmented message, now buffered internally.
        }
    }

private:
    /// @brief One frame exactly as it appeared on the wire, before any
    ///        fragmentation handling.
    struct RawFrame {
        bool fin;
        WsOpcode opcode;
        std::string payload;
    };

    // No `!frame.fin` check here: tryExtractRawFrame()'s validateControlFraming()
    // already rejects a fragmented control frame before a RawFrame is ever
    // returned, so every control frame reaching this point already has FIN=1.
    static WsFrame handleControlFrame(RawFrame& frame) {
        return WsFrame{.opcode = frame.opcode, .payload = std::move(frame.payload)};
    }

    /// @return The completed message once its last continuation (FIN=1)
    ///         arrives; `std::nullopt` while more fragments are expected.
    std::optional<WsFrame> handleContinuationFrame(RawFrame& frame) {
        if (!_assembling) {
            throw std::runtime_error("WsFrameReader: continuation frame with no message in progress");
        }
        feedAssemblyTextOrThrow(frame.payload);
        appendFragment(frame.payload);
        if (!frame.fin) {
            return std::nullopt;
        }
        if (assemblyIsText() && !_textUtf8.complete()) {
            resetAssembly();
            throw std::runtime_error("WsFrameReader: text message ends mid-UTF-8-sequence");
        }
        WsFrame completed{.opcode = _assemblyOpcode, .payload = std::move(_assembly)};
        resetAssembly();
        return completed;
    }

    /// @brief Handles a data (text/binary) frame, which starts a new message.
    /// @return The message immediately if `frame` was unfragmented (FIN=1);
    ///         `std::nullopt` if it started a fragmented message instead.
    std::optional<WsFrame> handleDataFrame(RawFrame& frame) {
        if (_assembling) {
            throw std::runtime_error("WsFrameReader: new data frame while a fragmented message is in progress");
        }
        if (frame.opcode == WsOpcode::kText && frame.fin) {
            ws_frame_impl::Utf8Validator validator;
            if (!validator.feed(frame.payload) || !validator.complete()) {
                throw std::runtime_error("WsFrameReader: text message contains invalid UTF-8");
            }
        }
        if (frame.fin) {
            return WsFrame{.opcode = frame.opcode,
                           .payload = std::move(frame.payload)};  // the common, unfragmented case
        }
        _assembling = true;
        _assemblyOpcode = frame.opcode;
        _textUtf8 = ws_frame_impl::Utf8Validator{};
        feedAssemblyTextOrThrow(frame.payload);
        _assembly.clear();
        appendFragment(frame.payload);
        return std::nullopt;
    }

    /// @brief Whether the message currently being reassembled is a text one,
    ///        and so subject to RFC 6455 §5.6's UTF-8 requirement. Derived
    ///        from `_assemblyOpcode` rather than tracked alongside it, so the
    ///        two cannot drift. Only meaningful while `_assembling`.
    [[nodiscard]] bool assemblyIsText() const { return _assemblyOpcode == WsOpcode::kText; }

    /// @brief Feeds one fragment of the in-progress message to the incremental
    ///        UTF-8 validator when that message is a text one, discarding the
    ///        partial message and throwing if the bytes cannot extend valid
    ///        UTF-8. A no-op for a binary message, whose payload is opaque.
    void feedAssemblyTextOrThrow(const std::string& payload) {
        if (assemblyIsText() && !_textUtf8.feed(payload)) {
            resetAssembly();
            throw std::runtime_error("WsFrameReader: text message contains invalid UTF-8");
        }
    }

    void resetAssembly() {
        _assembling = false;
        _textUtf8 = ws_frame_impl::Utf8Validator{};
        _assembly.clear();
        _assembly.shrink_to_fit();
    }

    void appendFragment(const std::string& payload) {
        // Bound the reassembled total, not just each frame: without this, a
        // peer could stream unlimited 1-byte continuations and grow this buffer
        // without ever tripping the per-frame cap.
        if (_assembly.size() + payload.size() > ::morph::wire::kMaxEnvelopeBytes) {
            resetAssembly();
            throw std::runtime_error("WsFrameReader: reassembled message exceeds kMaxEnvelopeBytes");
        }
        _assembly += payload;
    }

    /// @brief Validates RSV/opcode and returns the opcode, or throws.
    static WsOpcode validateFirstByte(std::uint8_t byte0) {
        if ((byte0 & 0x70U) != 0) {
            throw std::runtime_error("WsFrameReader: RSV bit set with no extension negotiated");
        }
        auto const opcode = static_cast<WsOpcode>(static_cast<std::uint8_t>(byte0 & 0x0FU));
        switch (opcode) {
            case WsOpcode::kContinuation:
            case WsOpcode::kText:
            case WsOpcode::kBinary:
            case WsOpcode::kClose:
            case WsOpcode::kPing:
            case WsOpcode::kPong:
                return opcode;
            default:
                throw std::runtime_error("WsFrameReader: reserved opcode");
        }
    }

    void validateMaskDirection(bool masked) const {
        if (masked != _expectMasked) {
            throw std::runtime_error(_expectMasked ? "WsFrameReader: unmasked frame from a client"
                                                   : "WsFrameReader: masked frame from a server");
        }
    }

    static bool isControlOpcode(WsOpcode opcode) { return (static_cast<std::uint8_t>(opcode) & 0x08U) != 0; }

    static void validateControlFraming(bool isControl, bool fin, std::uint8_t lenMarker) {
        if (!isControl) {
            return;
        }
        if (!fin) {
            throw std::runtime_error("WsFrameReader: control frames must not be fragmented");
        }
        if (lenMarker > 125) {
            throw std::runtime_error("WsFrameReader: control frame payload exceeds 125 bytes");
        }
    }

    /// @brief The result of decoding a (possibly extended) length field.
    struct LengthDecode {
        std::uint64_t payloadLen;
        std::size_t headerLen;
    };

    /// @return `std::nullopt` if the extended-length bytes are not fully
    ///         buffered yet; throws on a non-minimal encoding.
    [[nodiscard]] static std::optional<LengthDecode> decodeLength(std::string_view bytes, std::uint8_t lenMarker) {
        std::uint64_t payloadLen = lenMarker;
        std::size_t headerLen = 2;
        if (payloadLen == 126) {
            if (bytes.size() < 4) {
                return std::nullopt;
            }
            payloadLen = (static_cast<std::uint64_t>(static_cast<std::uint8_t>(bytes.at(2))) << 8) |
                         static_cast<std::uint64_t>(static_cast<std::uint8_t>(bytes.at(3)));
            if (payloadLen <= 125) {
                throw std::runtime_error("WsFrameReader: non-minimal 16-bit length encoding");
            }
            headerLen = 4;
        } else if (payloadLen == 127) {
            if (bytes.size() < 10) {
                return std::nullopt;
            }
            payloadLen = 0;
            for (std::size_t i = 0; i < 8; ++i) {
                payloadLen = (payloadLen << 8) | static_cast<std::uint8_t>(bytes.at(2 + i));
            }
            if (payloadLen <= 0xFFFFU) {
                throw std::runtime_error("WsFrameReader: non-minimal 64-bit length encoding");
            }
            headerLen = 10;
        }
        return LengthDecode{.payloadLen = payloadLen, .headerLen = headerLen};
    }

    /// @brief Copies out and (if masked) unmasks the payload bytes.
    [[nodiscard]] static std::string extractPayload(std::string_view bytes, std::size_t headerLen, std::size_t maskLen,
                                                    std::size_t payloadLen, bool masked) {
        std::string payload{bytes.substr(headerLen + maskLen, payloadLen)};
        if (masked) {
            std::array<std::uint8_t, 4> key{};
            // A fixed-size copy: the caller has already checked that the whole
            // frame, key included, is in `bytes`. GCC cannot bound a copy whose
            // length comes from substr() and, at -O3, reports it as overflowing
            // the four-byte key.
            std::memcpy(key.data(), bytes.substr(headerLen).data(), key.size());
            ws_frame_impl::applyMask(payload, key);
        }
        return payload;
    }

    static void validateClosePayload(const std::string& payload) {
        if (payload.empty()) {
            return;  // a Close with no body is legal and carries no status code
        }
        bool const validClosePayload =
            payload.size() >= 2 &&
            ws_frame_impl::isValidCloseCode(static_cast<std::uint16_t>(
                (static_cast<std::uint8_t>(payload.at(0)) << 8) | static_cast<std::uint8_t>(payload.at(1))));
        if (!validClosePayload) {
            throw std::runtime_error("WsFrameReader: close frame carries an invalid status code");
        }
        // RFC 6455 §5.5.1: whatever follows the two status-code bytes is a
        // human-readable reason that MUST be valid UTF-8, exactly as a Text
        // message's payload must be. A Close body is never fragmented (control
        // frames always carry FIN=1), so one self-contained pass suffices.
        ws_frame_impl::Utf8Validator reasonUtf8;
        if (!reasonUtf8.feed(std::string_view{payload}.substr(2)) || !reasonUtf8.complete()) {
            throw std::runtime_error("WsFrameReader: close frame reason is not valid UTF-8");
        }
    }

    std::optional<RawFrame> tryExtractRawFrame() {
        auto const bytes = unread();
        if (bytes.size() < 2) {
            return std::nullopt;
        }
        auto const byte0 = static_cast<std::uint8_t>(bytes.at(0));
        auto const byte1 = static_cast<std::uint8_t>(bytes.at(1));
        auto const opcode = validateFirstByte(byte0);
        bool const fin = (byte0 & 0x80U) != 0;
        bool const masked = (byte1 & 0x80U) != 0;
        validateMaskDirection(masked);
        std::uint8_t const lenMarker = byte1 & 0x7FU;
        validateControlFraming(isControlOpcode(opcode), fin, lenMarker);

        auto const decoded = decodeLength(bytes, lenMarker);
        if (!decoded) {
            return std::nullopt;
        }
        if (decoded->payloadLen > ::morph::wire::kMaxEnvelopeBytes) {
            throw std::runtime_error("WsFrameReader: frame payload exceeds kMaxEnvelopeBytes");
        }
        std::size_t const maskLen = masked ? 4 : 0;
        std::size_t const totalLen = decoded->headerLen + maskLen + static_cast<std::size_t>(decoded->payloadLen);
        if (bytes.size() < totalLen) {
            return std::nullopt;
        }
        std::string payload =
            extractPayload(bytes, decoded->headerLen, maskLen, static_cast<std::size_t>(decoded->payloadLen), masked);
        if (opcode == WsOpcode::kClose) {
            validateClosePayload(payload);
        }
        _head += totalLen;
        return RawFrame{.fin = fin, .opcode = opcode, .payload = std::move(payload)};
    }

    bool _expectMasked;
    std::string _buf;
    // Where the unread bytes start in `_buf`; what is before it has been extracted.
    std::size_t _head{0};
    // Reassembly state for a fragmented data message: `_assembly` accumulates
    // the payload and `_assemblyOpcode` remembers the opcode of the first
    // frame, since continuations carry opcode 0. `_textUtf8` tracks incremental
    // UTF-8 validity across fragments, since a multi-byte sequence can straddle
    // a fragment boundary.
    bool _assembling{false};
    WsOpcode _assemblyOpcode{WsOpcode::kText};
    ws_frame_impl::Utf8Validator _textUtf8;
    std::string _assembly;
};

}  // namespace morph::net::detail
