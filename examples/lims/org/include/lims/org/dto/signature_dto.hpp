// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <glaze/glaze.hpp>
#include <morph/core/records.hpp>
#include <morph/util/datetime.hpp>
#include <morph/util/secret.hpp>
#include <string>
#include <vector>

#include "lims/org/authorization/declared_guard.hpp"

/// @file
/// Electronic signatures: a person signs a record with what the signature means and why, and proves it is them with a
/// signing password the server checks. The password is never compared on a screen: a screen sends it, and the model
/// answers with a signature or a refusal that says how many attempts are left.

namespace lims {

/// @brief What a signature means. Closed: a name outside these is refused when the action is read.
enum class SignatureMeaning : std::uint8_t {
    Approved,  ///< The signer approves the record.
    Reviewed,  ///< The signer reviewed the record.
    Authored,  ///< The signer is its author.
};

/// @brief The shortest signing password, in bytes.
inline constexpr std::size_t kMinSigningPasswordBytes = 8;
/// @brief The longest signing password, in bytes.
inline constexpr std::size_t kMaxSigningPasswordBytes = 128;
/// @brief The wrong passwords in a row after which a person can no longer sign until a supervisor resets them.
inline constexpr std::int64_t kSigningAttempts = 5;
/// @brief The PBKDF2-HMAC-SHA256 iteration count a new signing password is stored with: the current guidance for
///        that function. Each password keeps the count it was stored with.
inline constexpr std::int64_t kSigningIterations = 600'000;
/// @brief The longest record reference a signature names, in bytes.
inline constexpr std::size_t kMaxSignedRecordBytes = 64;
/// @brief The longest reason a signature gives, in bytes.
inline constexpr std::size_t kMaxSignatureReasonBytes = 512;

/// @brief Sets the caller's own signing password.
///
/// The first time `current` is empty. Once a password is set, `current` must be it: a wrong one counts as a failed
/// attempt, as a wrong signature does, and a locked person cannot change it. Its journal entry shows neither password.
struct SetSigningPassword {
    /// @brief The password set now; empty when none is set yet.
    ::morph::Secret<std::string> current;
    /// @brief The new password.
    ::morph::Secret<std::string> next;

    /// @brief Sent by its button, never per keystroke.
    static constexpr bool explicitSubmit = true;

    /// @brief Whether the request is well-formed.
    /// @return `true` when `next` is 8 to 128 bytes and `current` at most 128.
    [[nodiscard]] bool validate() const noexcept {
        return next.reveal().size() >= kMinSigningPasswordBytes && next.reveal().size() <= kMaxSigningPasswordBytes &&
               current.reveal().size() <= kMaxSigningPasswordBytes;
    }
};

/// @brief Clears a person's signing password and their failed attempts, so they set a new one. A supervisor's, and
///        never their own.
struct ResetSigningPassword {
    using guard = ::lims::DeclaredRuleGuard;

    /// @brief Whose password.
    std::string principal;

    /// @brief Sent by its button, never per keystroke.
    static constexpr bool explicitSubmit = true;

    /// @brief Whether the request is well-formed.
    /// @return `true` when a principal of 1 to 64 bytes is named.
    [[nodiscard]] bool validate() const noexcept { return !principal.empty() && principal.size() <= 64; }
};

/// @brief Signs a record as the caller. Needs the verifier role.
///
/// Refused with `lims.sign.noPassword` when the caller has set no signing password, `lims.sign.locked` after
/// `kSigningAttempts` wrong ones in a row, and `lims.sign.wrongPassword` (argument `attemptsLeft`) for a wrong one,
/// which is counted before the refusal is thrown. Its journal entry shows no password. No action removes the signature
/// it stores.
struct SignRecord {
    using guard = ::lims::DeclaredRuleGuard;

    /// @brief The record signed, such as a sample's reference.
    std::string record;
    /// @brief What the signature means.
    SignatureMeaning meaning = SignatureMeaning::Approved;
    /// @brief Why the signer signs.
    std::string reason;
    /// @brief The signer's signing password.
    ::morph::Secret<std::string> password;

    /// @brief Sent by its button, never per keystroke.
    static constexpr bool explicitSubmit = true;

    /// @brief Whether the request is well-formed.
    /// @return `true` when a record of 1 to 64 bytes, a reason of 1 to 512 bytes and a password of 1 to 128 bytes are
    ///         given.
    [[nodiscard]] bool validate() const noexcept {
        return !record.empty() && record.size() <= kMaxSignedRecordBytes && !reason.empty() &&
               reason.size() <= kMaxSignatureReasonBytes && !password.reveal().empty() &&
               password.reveal().size() <= kMaxSigningPasswordBytes;
    }
};

/// @brief One stored signature.
struct SignatureView {
    /// @brief The signature's id.
    std::int64_t id = 0;
    /// @brief The record signed.
    std::string record;
    /// @brief What it means.
    SignatureMeaning meaning = SignatureMeaning::Approved;
    /// @brief Why it was given.
    std::string reason;
    /// @brief The signer's principal.
    std::string signer;
    /// @brief The signer's display name, or their login when they have none.
    std::string signerName;
    /// @brief When it was given.
    ::morph::time::Timestamp signedAt;
};

/// @brief Lists the signatures of one record, oldest first.
struct ListSignatures {
    /// @brief The record.
    std::string record;

    /// @brief Whether the request is well-formed.
    /// @return `true` when a record of 1 to 64 bytes is named.
    [[nodiscard]] bool validate() const noexcept { return !record.empty() && record.size() <= kMaxSignedRecordBytes; }
};

/// @brief The signatures of one record.
struct ListSignaturesResult {
    /// @brief The signatures, oldest first.
    std::vector<SignatureView> signatures;
};

/// @brief The caller's own signing status.
struct GetSigningStatus {
    /// @brief Always ready.
    /// @return `true`.
    [[nodiscard]] static bool validate() noexcept { return true; }
};

/// @brief One person's signing status.
struct SigningStatusView {
    /// @brief The principal.
    std::string id;
    /// @brief Their display name, or their login when they have none.
    std::string displayName;
    /// @brief Whether they have set a signing password.
    bool hasPassword = false;
    /// @brief The wrong passwords they may still give before signing locks.
    std::int64_t attemptsLeft = kSigningAttempts;
    /// @brief Whether signing is locked until a supervisor resets it.
    bool locked = false;
};

}  // namespace lims

/// @brief Reflects `SignatureMeaning` as its enumerator name.
template <>
struct glz::meta<lims::SignatureMeaning> {
    using enum lims::SignatureMeaning;

    /// @brief The enumerator ⇄ name mapping glaze reads and writes.
    static constexpr auto value = glz::enumerate(Approved, Reviewed, Authored);
};

BRIDGE_REGISTER_RECORD(lims::SignatureView, "Org_Signature")
// A status is keyed by its principal, which another person's screen must not learn from a change event.
BRIDGE_REGISTER_RECORD(lims::SigningStatusView, "Org_SigningStatus", ::morph::record::privateKeys)
