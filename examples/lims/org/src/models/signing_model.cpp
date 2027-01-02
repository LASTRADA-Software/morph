// SPDX-License-Identifier: Apache-2.0
#include "lims/org/models/signing_model.hpp"

#include <Lightweight/DataMapper/DataMapper.hpp>
#include <Lightweight/SqlStatement.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <morph/session/session_auth.hpp>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "lims/org/core/errors.hpp"
#include "lims/org/core/model_support.hpp"
#include "lims/org/core/principal.hpp"
#include "lims/org/db/org_entity.hpp"
#include "lims/org/models/org_model.hpp"

namespace lims {

namespace {

// The count new passwords are stored with; a test lowers it through `SigningModel::useIterations`.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
std::atomic<std::int64_t> gIterations{kSigningIterations};
constexpr std::size_t kSaltBytes = 16;

std::string hexOf(std::string_view bytes) {
    constexpr std::string_view kDigits = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (char const byte : bytes) {
        auto const value = static_cast<unsigned char>(byte);
        out.push_back(kDigits.at(value >> 4U));
        out.push_back(kDigits.at(value & 0x0FU));
    }
    return out;
}

std::string bytesOf(std::string_view hex) {
    auto const nibble = [](char digit) {
        return static_cast<unsigned int>(digit >= 'a' ? digit - 'a' + 10 : digit - '0');
    };
    std::string out;
    out.reserve(hex.size() / 2);
    for (std::size_t at = 0; at + 1 < hex.size(); at += 2) {
        out.push_back(static_cast<char>((nibble(hex.at(at)) << 4U) | nibble(hex.at(at + 1))));
    }
    return out;
}

// PBKDF2-HMAC-SHA256 (RFC 8018), one 32-byte block. The password, then the salt, in the RFC's order.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
std::string derivedKey(std::string_view password, std::string_view salt, std::int64_t iterations) {
    std::string first{salt};
    first.append(std::string_view{"\0\0\0\1", 4});
    std::string previous = ::morph::session::hmacSha256(password, first);
    std::string key = previous;
    for (std::int64_t round = 1; round < iterations; ++round) {
        previous = ::morph::session::hmacSha256(password, previous);
        for (std::size_t at = 0; at < key.size(); ++at) {
            key.at(at) = static_cast<char>(key.at(at) ^ previous.at(at));
        }
    }
    return key;
}

// Compares every byte whatever the first difference, so the time taken says nothing about where it is.
bool sameBytes(std::string_view lhs, std::string_view rhs) {
    if (lhs.size() != rhs.size()) {
        return false;
    }
    unsigned int difference = 0;
    for (std::size_t at = 0; at < lhs.size(); ++at) {
        difference |= static_cast<unsigned char>(lhs.at(at)) ^ static_cast<unsigned char>(rhs.at(at));
    }
    return difference == 0;
}

std::string freshSalt() {
    std::random_device device;
    std::string salt(kSaltBytes, '\0');
    std::ranges::generate(salt, [&device] { return static_cast<char>(device() & 0xFFU); });
    return salt;
}

std::optional<db::SigningCredentialRecord> credentialOf(Lightweight::DataMapper& mapper, std::string_view principal) {
    return mapper.Query<db::SigningCredentialRecord>()
        .Where(::Lightweight::FieldNameOf<&db::SigningCredentialRecord::principal>, "=", std::string{principal})
        .First();
}

void setPassword(db::SigningCredentialRecord& row, std::string_view password) {
    std::string const salt = freshSalt();
    row.salt = Lightweight::SqlAnsiString<64>{hexOf(salt)};
    std::int64_t const iterations = SigningModel::iterations();
    row.iterations = iterations;
    row.digest = Lightweight::SqlAnsiString<64>{hexOf(derivedKey(password, salt, iterations))};
    row.failures = 0;
}

bool isLocked(db::SigningCredentialRecord const& row) { return row.failures.Value() >= kSigningAttempts; }

// Claims one attempt for @p row: moves its count from what was read to one more, only if no other attempt moved it
// meanwhile. A lost claim re-reads the row and tries again, so attempts made at once are each counted and the bound
// holds however many arrive together.
void claimAttempt(Lightweight::DataMapper& mapper, db::SigningCredentialRecord& row, std::string_view action) {
    for (;;) {
        if (isLocked(row)) {
            throw Forbidden{
                "lims.sign.locked", {}, std::string{action} + ": signing is locked after too many attempts"};
        }
        auto query = mapper.Connection().Query(db::SigningCredentialRecord::TableName).Update();
        query.Set("failures", row.failures.Value() + 1);
        (void)query.Where("id", "=", static_cast<std::int64_t>(row.id.Value()))
            .Where("failures", "=", row.failures.Value());
        Lightweight::SqlStatement statement{mapper.Connection()};
        if (statement.ExecuteDirect(query.ToSql()).NumRowsAffected() == 1U) {
            row.failures = row.failures.Value() + 1;
            return;
        }
        auto reread = credentialOf(mapper, row.principal.Value().ToStringView());
        if (!reread.has_value()) {
            throw Conflict{std::string{action} + ": the signing password was reset meanwhile"};
        }
        row = *reread;
    }
}

// Checks @p password against @p row. The attempt is counted before the password is compared, and the count stays
// whatever happens next; only a right password clears it. So no more than `kSigningAttempts` wrong passwords are
// ever compared before a reset, even when they arrive at once.
void requirePassword(Lightweight::DataMapper& mapper, std::string_view action, db::SigningCredentialRecord& row,
                     std::string_view password) {
    claimAttempt(mapper, row, action);
    std::string const salt = bytesOf(row.salt.Value().ToStringView());
    std::string const expected = bytesOf(row.digest.Value().ToStringView());
    if (sameBytes(derivedKey(password, salt, row.iterations.Value()), expected)) {
        row.failures = 0;
        mapper.Update(row);
        return;
    }
    std::int64_t const left = std::max<std::int64_t>(0, kSigningAttempts - row.failures.Value());
    throw ValidationError{"lims.sign.wrongPassword",
                          {{.name = "attemptsLeft", .value = std::to_string(left)}},
                          std::string{action} + ": the signing password is wrong"};
}

SignatureView viewOf(db::SignatureRecord const& row) {
    std::string const signer{row.signer.Value().ToStringView()};
    return SignatureView{.id = static_cast<std::int64_t>(row.id.Value()),
                         .record = std::string{row.record.Value().ToStringView()},
                         .meaning = static_cast<SignatureMeaning>(row.meaning.Value()),
                         .reason = std::string{row.reason.Value()},
                         .signer = signer,
                         .signerName = OrgModel::displayNameOf(signer),
                         .signedAt = timestampFromMillis(row.signedAt.Value())};
}

}  // namespace

std::int64_t SigningModel::iterations() noexcept { return gIterations.load(); }

void SigningModel::useIterations(std::int64_t count) noexcept { gIterations.store(std::max<std::int64_t>(1, count)); }

SigningStatusView SigningModel::statusOf(std::string_view principal) {
    Lightweight::DataMapper mapper;
    auto const row = credentialOf(mapper, principal);
    SigningStatusView status{.id = std::string{principal},
                             .displayName = OrgModel::displayNameOf(principal),
                             .hasPassword = row.has_value(),
                             .attemptsLeft = kSigningAttempts,
                             .locked = false};
    if (row.has_value()) {
        status.attemptsLeft = std::max<std::int64_t>(0, kSigningAttempts - row->failures.Value());
        status.locked = isLocked(*row);
    }
    return status;
}

// An action handler: the registry calls it on the instance, like every other.
// NOLINTNEXTLINE(readability-convert-member-functions-to-static)
SigningStatusView SigningModel::execute(const SetSigningPassword& action) {
    requirePrincipal();
    if (!action.validate()) {
        throw ValidationError{"SetSigningPassword: a password of 8 to 128 bytes is required"};
    }
    std::string const caller = currentPrincipal();
    Lightweight::DataMapper mapper;
    auto existing = credentialOf(mapper, caller);
    if (existing.has_value()) {
        requirePassword(mapper, "SetSigningPassword", *existing, action.current.reveal());
        setPassword(*existing, action.next.reveal());
        mapper.Update(*existing);
        return statusOf(caller);
    }
    db::SigningCredentialRecord row;
    row.principal = Lightweight::SqlAnsiString<64>{caller};
    setPassword(row, action.next.reveal());
    // A concurrent first setting wins the unique index, and this one is refused rather than replacing it unchecked.
    try {
        mapper.Create(row);
    } catch (Lightweight::SqlException const&) {
        if (credentialOf(mapper, caller).has_value()) {
            throw Conflict{"SetSigningPassword: a signing password was set meanwhile"};
        }
        throw;
    }
    return statusOf(caller);
}

// NOLINTNEXTLINE(readability-convert-member-functions-to-static)
SigningStatusView SigningModel::execute(const ResetSigningPassword& action) {
    requirePrincipal();
    if (!action.validate()) {
        throw ValidationError{"ResetSigningPassword: a principal of 1 to 64 bytes is required"};
    }
    Lightweight::DataMapper mapper;
    if (auto existing = credentialOf(mapper, action.principal); existing.has_value()) {
        mapper.Delete(*existing);
    }
    return statusOf(action.principal);
}

// NOLINTNEXTLINE(readability-convert-member-functions-to-static)
SignatureView SigningModel::execute(const SignRecord& action) {
    requirePrincipal();
    if (!action.validate()) {
        throw ValidationError{
            "SignRecord: a record of 1 to 64 bytes, a reason of 1 to 512 bytes and a password are required"};
    }
    std::string const caller = currentPrincipal();
    Lightweight::DataMapper mapper;
    auto credential = credentialOf(mapper, caller);
    if (!credential.has_value()) {
        throw Forbidden{"lims.sign.noPassword", {}, "SignRecord: the signer has set no signing password"};
    }
    requirePassword(mapper, "SignRecord", *credential, action.password.reveal());
    db::SignatureRecord row;
    row.record = Lightweight::SqlAnsiString<64>{action.record};
    row.meaning = static_cast<int>(action.meaning);
    row.reason = Lightweight::SqlDynamicAnsiString<512>{action.reason};
    row.signer = Lightweight::SqlAnsiString<64>{caller};
    row.signedAt = nowMillis();
    mapper.Create(row);
    return viewOf(row);
}

// NOLINTNEXTLINE(readability-convert-member-functions-to-static)
SigningStatusView SigningModel::execute(const GetSigningStatus& /*action*/) {
    requirePrincipal();
    return statusOf(currentPrincipal());
}

// NOLINTNEXTLINE(readability-convert-member-functions-to-static)
ListSignaturesResult SigningModel::execute(const ListSignatures& action) {
    requirePrincipal();
    if (!action.validate()) {
        throw ValidationError{"ListSignatures: a record of 1 to 64 bytes is required"};
    }
    Lightweight::DataMapper mapper;
    auto rows = mapper.Query<db::SignatureRecord>()
                    .Where(::Lightweight::FieldNameOf<&db::SignatureRecord::record>, "=", action.record)
                    .All();
    std::ranges::sort(rows, {}, [](db::SignatureRecord const& row) { return row.id.Value(); });
    ListSignaturesResult result;
    result.signatures.reserve(rows.size());
    for (db::SignatureRecord const& row : rows) {
        result.signatures.push_back(viewOf(row));
    }
    return result;
}

}  // namespace lims

// The registrars are compiled here, once, rather than in every translation unit that includes the header.
// The registration macros declare a non-const status object each.
// NOLINTBEGIN(misc-const-correctness)
BRIDGE_REGISTER_MODEL_SOURCE(lims::SigningModel)
BRIDGE_REGISTER_ACTION_SOURCE(lims::SigningModel, lims::SetSigningPassword)
BRIDGE_REGISTER_ACTION_SOURCE(lims::SigningModel, lims::ResetSigningPassword)
BRIDGE_REGISTER_ACTION_SOURCE(lims::SigningModel, lims::SignRecord)
BRIDGE_REGISTER_ACTION_SOURCE(lims::SigningModel, lims::GetSigningStatus)
BRIDGE_REGISTER_ACTION_SOURCE(lims::SigningModel, lims::ListSignatures)
// NOLINTEND(misc-const-correctness)
