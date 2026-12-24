// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <morph/core/bridge.hpp>
#include <morph/core/effects.hpp>
#include <morph/core/registry.hpp>
#include <morph/ui/author.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "lims/org/dto/signature_dto.hpp"

namespace lims {

/// @brief Electronic signatures and the signing passwords that prove them.
///
/// A password is kept only as a salted PBKDF2-HMAC-SHA256 digest, and every check of one runs here: a screen sends
/// the password and words the answer. Wrong passwords are counted per person whether the attempt was a signature or a
/// change of password; after `kSigningAttempts` in a row the person can neither sign nor change it until a supervisor
/// resets it. Stateless: every answer reads the database.
class SigningModel {
public:
    /// @brief Sets the caller's own signing password.
    /// @param action The current and the new password.
    /// @return The caller's status afterwards.
    /// @throws ValidationError for a malformed request, or `lims.sign.wrongPassword` when `current` is not the
    ///         password set; `Forbidden` (`lims.sign.locked`) when the caller is locked.
    SigningStatusView execute(const SetSigningPassword& action);

    /// @brief Clears a person's signing password and their failed attempts.
    /// @param action The person.
    /// @return Their status afterwards: no password, not locked.
    /// @throws ValidationError for a malformed request.
    SigningStatusView execute(const ResetSigningPassword& action);

    /// @brief Signs a record as the caller.
    /// @param action The record, the meaning, the reason and the password.
    /// @return The stored signature.
    /// @throws ValidationError for a malformed request, or `lims.sign.wrongPassword` (argument `attemptsLeft`) for a
    ///         wrong password, counted before it is thrown; `Forbidden` (`lims.sign.noPassword`) when the caller has
    ///         none set, or (`lims.sign.locked`) when the caller is locked.
    SignatureView execute(const SignRecord& action);

    /// @brief The caller's own signing status.
    /// @param action Nothing.
    /// @return The status.
    SigningStatusView execute(const GetSigningStatus& action);

    /// @brief The signatures of one record, oldest first.
    /// @param action The record.
    /// @return Its signatures.
    /// @throws ValidationError for a malformed request.
    ListSignaturesResult execute(const ListSignatures& action);

    /// @brief One person's status, as `GetSigningStatus` answers it for them.
    /// @param principal The person.
    /// @return Their status.
    [[nodiscard]] static SigningStatusView statusOf(std::string_view principal);

    /// @brief The PBKDF2 iteration count a password set from now on is stored with. A check always uses the count
    ///        stored with the password, so changing this never invalidates a stored one.
    /// @return `kSigningIterations`, unless a test lowered it with `useIterations`.
    [[nodiscard]] static std::int64_t iterations() noexcept;

    /// @brief Sets the count passwords set from now on are stored with, for the whole process. A test lowers it so
    ///        that deriving a key does not dominate its time; production never calls it.
    /// @param count The count, at least 1.
    static void useIterations(std::int64_t count) noexcept;
};

}  // namespace lims

// Each action's declared rule must be visible wherever the action is executed: the guard the action names judges it.
#include "lims/org/authorization/org_authorization.hpp"

// The declaration macros declare a non-const status object each.
// NOLINTBEGIN(misc-const-correctness)
BRIDGE_DECLARE_MODEL(lims::SigningModel, "SigningModel")
// The two actions that carry a password are not journaled: a journal entry holds the whole action. What they did is
// in the model's own tables, where a signature is never updated or removed.
BRIDGE_DECLARE_ACTION(lims::SigningModel, lims::SetSigningPassword, "SetSigningPassword", ::morph::model::Loggable::No)
BRIDGE_REGISTER_EFFECTS(lims::SetSigningPassword, ::morph::effects::changes<lims::SigningStatusView>)
BRIDGE_DECLARE_ACTION(lims::SigningModel, lims::ResetSigningPassword, "ResetSigningPassword")
BRIDGE_REGISTER_EFFECTS(lims::ResetSigningPassword, ::morph::effects::changes<lims::SigningStatusView>)
BRIDGE_DECLARE_ACTION(lims::SigningModel, lims::SignRecord, "SignRecord", ::morph::model::Loggable::No)
BRIDGE_REGISTER_EFFECTS(lims::SignRecord, ::morph::effects::changes<lims::SignatureView>,
                        ::morph::effects::changes<lims::SigningStatusView>)
BRIDGE_DECLARE_ACTION(lims::SigningModel, lims::GetSigningStatus, "GetSigningStatus", ::morph::model::Loggable::No)
BRIDGE_DECLARE_ACTION(lims::SigningModel, lims::ListSignatures, "ListSignatures", ::morph::model::Loggable::No)
// NOLINTEND(misc-const-correctness)

template <>
struct morph::ui::author::ModelFacts<lims::SigningModel> {
    static constexpr bool stateless = true;
};

/// @brief Signing sends the signer's password: it is never offered as a chat tool and never queued offline.
template <>
struct morph::ui::author::ActionFacts<lims::SignRecord> {
    /// @brief It sends a credential.
    static constexpr bool credential = true;

    /// @brief None: the reply carries no server-calculated row field.
    /// @return No field.
    [[nodiscard]] static std::vector<std::string> calculatedFields() { return {}; }

    /// @brief None: the reply carries no secret.
    /// @return No field.
    [[nodiscard]] static std::vector<std::string> secretFields() { return {}; }
};

/// @brief Setting the signing password sends the current and the new one, so it is a credential action as signing is.
template <>
struct morph::ui::author::ActionFacts<lims::SetSigningPassword> {
    /// @brief It sends a credential.
    static constexpr bool credential = true;

    /// @brief None: the reply carries no server-calculated row field.
    /// @return No field.
    [[nodiscard]] static std::vector<std::string> calculatedFields() { return {}; }

    /// @brief None: the reply carries no secret.
    /// @return No field.
    [[nodiscard]] static std::vector<std::string> secretFields() { return {}; }
};
