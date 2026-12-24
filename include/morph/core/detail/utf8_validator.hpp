// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

namespace morph::wire::detail {

/// @brief Incremental UTF-8 validator for RFC 6455 §5.6's requirement that a
/// text message's payload be valid UTF-8, which every morph receiver applies
/// to a binary message too. Incremental because a multi-byte sequence can
/// straddle a fragment boundary, so validating each fragment in isolation
/// would reject legal input.
class Utf8Validator {
public:
    /// @brief Feeds the next bytes of the message.
    /// @param data The bytes, continuing where the last call stopped.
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

    /// @brief Whether the bytes fed so far end on a sequence boundary.
    /// @return `true` if no multi-byte sequence was left dangling -- call at
    ///         the end of a (possibly reassembled) message.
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

/// @brief Whether @p data is complete, valid UTF-8.
/// @param data The bytes to check.
/// @return `true` when every sequence in @p data is valid and none is left open.
[[nodiscard]] inline bool isValidUtf8(std::string_view data) {
    Utf8Validator validator;
    return validator.feed(data) && validator.complete();
}

/// @brief The bytes of @p data with each byte that does not start a complete,
///        valid sequence replaced by U+FFFD; valid sequences are kept as they are.
/// @param data The bytes to repair.
/// @return Valid UTF-8, equal to @p data when @p data already is.
[[nodiscard]] inline std::string repairUtf8(std::string_view data) {
    constexpr std::string_view kReplacement = "\xEF\xBF\xBD";
    std::string out;
    out.reserve(data.size());
    std::size_t at = 0;
    while (at < data.size()) {
        Utf8Validator validator;
        std::size_t length = 0;
        bool valid = false;
        while (at + length < data.size()) {
            if (!validator.feed(data.substr(at + length, 1))) {
                break;
            }
            ++length;
            if (validator.complete()) {
                valid = true;
                break;
            }
        }
        if (valid) {
            out.append(data.substr(at, length));
            at += length;
        } else {
            out.append(kReplacement);
            ++at;
        }
    }
    return out;
}

}  // namespace morph::wire::detail
