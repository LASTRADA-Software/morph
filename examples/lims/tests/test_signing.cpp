// SPDX-License-Identifier: Apache-2.0
//
// Electronic signatures: a signing password kept as a salted digest, checked by the model, with a bounded count of
// wrong attempts; and the signatures it stores.

#include <Lightweight/DataMapper/DataMapper.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <morph/core/action_guard.hpp>
#include <morph/core/model.hpp>
#include <morph/core/registry.hpp>
#include <morph/journal/action_log_json.hpp>
#include <morph/journal/journal.hpp>
#include <string>

#include "lims/org/core/errors.hpp"
#include "lims/org/db/org_entity.hpp"
#include "lims/org/dto/signature_dto.hpp"
#include "lims/org/models/signing_model.hpp"
#include "lims_test_support.hpp"
#include "testkit/db_fixture.hpp"
#include "testkit/storage_owner.hpp"

using lims::test::ScopedPrincipal;
using morph::ladder::testkit::DbFixture;

namespace {

constexpr char const* kPassword = "correct horse";

// The rung's test database, with new passwords stored at a low iteration count: 600,000 rounds of the reference
// SHA-256 per check would make each case take seconds. The count a password is checked with is its own.
class SigningFixture : public DbFixture {
public:
    SigningFixture() { lims::SigningModel::useIterations(kTestIterations); }

    static constexpr std::int64_t kTestIterations = 1'000;
};

// The argument @p name of @p refusal, or empty.
std::string argOf(lims::LimsError const& refusal, std::string const& name) {
    for (auto const& arg : refusal.args()) {
        if (arg.name == name) {
            return arg.value;
        }
    }
    return {};
}

// Signs @p record as the scoped principal with @p password, and returns the refusal's code, or empty when it signed.
std::string signWith(std::string const& password, std::string const& record = "WS-1") {
    lims::SigningModel signing;
    try {
        static_cast<void>(signing.execute(lims::SignRecord{.record = record,
                                                           .meaning = lims::SignatureMeaning::Reviewed,
                                                           .reason = "Checked",
                                                           .password = password}));
        return {};
    } catch (lims::LimsError const& refusal) {
        return refusal.code();
    }
}

// The stored credential row of @p principal.
std::optional<lims::db::SigningCredentialRecord> credentialRow(std::string const& principal) {
    Lightweight::DataMapper mapper;
    return mapper.Query<lims::db::SigningCredentialRecord>()
        .Where(::Lightweight::FieldNameOf<&lims::db::SigningCredentialRecord::principal>, "=", principal)
        .First();
}

}  // namespace

// Mutation: store the password itself (the digest equals it), or one salt for everyone (two equal passwords agree).
TEST_CASE("signing: a password is stored only as a salted digest", "[lims][signing]") {
    SigningFixture const fixture;
    {
        ScopedPrincipal const anna{"anna"};
        lims::SigningModel signing;
        auto const status = signing.execute(lims::SetSigningPassword{.current = "", .next = kPassword});
        CHECK(status.hasPassword);
        CHECK(status.attemptsLeft == lims::kSigningAttempts);
        CHECK_FALSE(status.locked);
    }
    {
        ScopedPrincipal const ben{"ben"};
        lims::SigningModel signing;
        static_cast<void>(signing.execute(lims::SetSigningPassword{.current = "", .next = kPassword}));
    }
    auto const anna = credentialRow("anna");
    auto const ben = credentialRow("ben");
    REQUIRE(anna.has_value());
    REQUIRE(ben.has_value());
    if (!anna || !ben) {
        return;
    }
    std::string const annaDigest{anna->digest.Value().ToStringView()};
    CHECK(annaDigest.size() == 64U);
    CHECK_FALSE(annaDigest.contains("correct"));
    CHECK(anna->salt.Value().ToStringView() != ben->salt.Value().ToStringView());
    CHECK(annaDigest != std::string{ben->digest.Value().ToStringView()});
}

// Mutation: compare the password on the screen's side only (the model signs anything), or skip storing the signature.
TEST_CASE("signing: the right password signs and stores the signature with its meaning and reason",
          "[lims][signing]") {
    SigningFixture const fixture;
    ScopedPrincipal const anna{"anna"};
    lims::SigningModel signing;
    static_cast<void>(signing.execute(lims::SetSigningPassword{.current = "", .next = kPassword}));
    auto const signature = signing.execute(lims::SignRecord{.record = "WS-1",
                                                            .meaning = lims::SignatureMeaning::Approved,
                                                            .reason = "Within spec",
                                                            .password = kPassword});
    CHECK(signature.signer == "anna");
    CHECK(signature.signerName == "anna");
    CHECK(signature.meaning == lims::SignatureMeaning::Approved);
    CHECK(signature.signedAt.hasValue());
    auto const listed = signing.execute(lims::ListSignatures{.record = "WS-1"});
    REQUIRE(listed.signatures.size() == 1U);
    CHECK(listed.signatures.front().reason == "Within spec");
    CHECK(signing.execute(lims::ListSignatures{.record = "WS-2"}).signatures.empty());
}

TEST_CASE("signing: nobody signs before setting a password", "[lims][signing]") {
    SigningFixture const fixture;
    ScopedPrincipal const anna{"anna"};
    CHECK(signWith(kPassword) == "lims.sign.noPassword");
    lims::SigningModel signing;
    CHECK_FALSE(signing.execute(lims::GetSigningStatus{}).hasPassword);
}

// Mutations: count a wrong attempt after the refusal is built but never store it (the count stays 0); let a right
// password through once locked; clear the count on a wrong one.
TEST_CASE("signing: wrong passwords are counted, and the fifth locks signing until a supervisor resets it",
          "[lims][signing]") {
    SigningFixture const fixture;
    {
        ScopedPrincipal const anna{"anna"};
        lims::SigningModel signing;
        static_cast<void>(signing.execute(lims::SetSigningPassword{.current = "", .next = kPassword}));
        // A right password clears the count, so two wrong ones and a right one leave the full five.
        CHECK(signWith("wrong-1") == "lims.sign.wrongPassword");
        CHECK(signWith("wrong-2") == "lims.sign.wrongPassword");
        CHECK(signing.execute(lims::GetSigningStatus{}).attemptsLeft == 3);
        CHECK(signWith(kPassword).empty());
        CHECK(signing.execute(lims::GetSigningStatus{}).attemptsLeft == 5);

        for (std::int64_t left = 4; left >= 0; --left) {
            try {
                static_cast<void>(signing.execute(lims::SignRecord{.record = "WS-1",
                                                                   .meaning = lims::SignatureMeaning::Approved,
                                                                   .reason = "Checked",
                                                                   .password = "nope"}));
                FAIL("a wrong password signed");
            } catch (lims::ValidationError const& refusal) {
                CHECK(refusal.code() == "lims.sign.wrongPassword");
                CHECK(argOf(refusal, "attemptsLeft") == std::to_string(left));
            }
        }
        CHECK(signing.execute(lims::GetSigningStatus{}).locked);
        // Locked, the right password no longer signs, and the password cannot be changed around the lock.
        CHECK(signWith(kPassword) == "lims.sign.locked");
        CHECK_THROWS_AS(signing.execute(lims::SetSigningPassword{.current = kPassword, .next = "another one"}),
                        lims::Forbidden);
        CHECK(signing.execute(lims::ListSignatures{.record = "WS-1"}).signatures.size() == 1U);
    }
    lims::test::grant("sam", lims::LimsRole::Supervisor);
    {
        ScopedPrincipal const sam{"sam"};
        lims::SigningModel signing;
        auto const reset = ::morph::model::executeChecked(signing, lims::ResetSigningPassword{.principal = "anna"});
        CHECK_FALSE(reset.hasPassword);
        CHECK_FALSE(reset.locked);
    }
    ScopedPrincipal const anna{"anna"};
    lims::SigningModel signing;
    static_cast<void>(signing.execute(lims::SetSigningPassword{.current = "", .next = "a new password"}));
    CHECK(signWith("a new password").empty());
}

// Mutation: replace the password without checking `current` (the second setting succeeds with a wrong one).
TEST_CASE("signing: changing the password needs the current one, and a wrong one is an attempt", "[lims][signing]") {
    SigningFixture const fixture;
    ScopedPrincipal const anna{"anna"};
    lims::SigningModel signing;
    static_cast<void>(signing.execute(lims::SetSigningPassword{.current = "", .next = kPassword}));
    CHECK_THROWS_AS(signing.execute(lims::SetSigningPassword{.current = "", .next = "taken over"}),
                    lims::ValidationError);
    CHECK(signing.execute(lims::GetSigningStatus{}).attemptsLeft == 4);
    CHECK(signWith("taken over") == "lims.sign.wrongPassword");
    static_cast<void>(signing.execute(lims::SetSigningPassword{.current = kPassword, .next = "replacement"}));
    CHECK(signWith("replacement").empty());
    CHECK(signWith(kPassword) == "lims.sign.wrongPassword");
}

// The bounds are the action's own: one byte past each is refused before anything is read or written.
TEST_CASE("signing: a password shorter than eight or longer than 128 bytes is refused", "[lims][signing]") {
    CHECK_FALSE(lims::SetSigningPassword{.current = "", .next = std::string(7, 'x')}.validate());
    CHECK(lims::SetSigningPassword{.current = "", .next = std::string(8, 'x')}.validate());
    CHECK(lims::SetSigningPassword{.current = "", .next = std::string(128, 'x')}.validate());
    CHECK_FALSE(lims::SetSigningPassword{.current = "", .next = std::string(129, 'x')}.validate());
    CHECK_FALSE(lims::SignRecord{.record = std::string(65, 'r'), .reason = "r", .password = "p"}.validate());
    CHECK_FALSE(lims::SignRecord{.record = "r", .reason = std::string(513, 'r'), .password = "p"}.validate());
    CHECK_FALSE(lims::SignRecord{.record = "r", .reason = "r", .password = ""}.validate());
}

// Mutations: drop the verifier role from SignRecord's rule; drop notOnSelf from ResetSigningPassword's.
TEST_CASE("signing: signing needs the verifier role, and nobody resets their own password", "[lims][signing]") {
    SigningFixture const fixture;
    lims::test::grant("sam", lims::LimsRole::Supervisor);
    ScopedPrincipal const sam{"sam"};
    lims::SigningModel signing;
    static_cast<void>(signing.execute(lims::SetSigningPassword{.current = "", .next = kPassword}));
    CHECK_THROWS_AS(
        ::morph::model::executeChecked(signing, lims::SignRecord{.record = "WS-1",
                                                                 .meaning = lims::SignatureMeaning::Approved,
                                                                 .reason = "Checked",
                                                                 .password = kPassword}),
        lims::Forbidden);
    CHECK_THROWS_AS(::morph::model::executeChecked(signing, lims::ResetSigningPassword{.principal = "sam"}),
                    lims::Forbidden);
}

// Mutation: declare a password member as a plain std::string again (the entry holds it).
TEST_CASE("signing: the actions that carry a password are journaled without it", "[lims][signing]") {
    SigningFixture const fixture;
    lims::test::grant("vera", lims::LimsRole::Verifier);
    auto const log = std::make_shared<morph::journal::InMemoryActionLog>(morph::ladder::testkit::storageOwner());
    auto const holder = morph::model::detail::defaultRegistry().create("SigningModel");
    holder->attachActionLog(log, std::string{});
    auto& dispatcher = morph::model::detail::defaultDispatcher();
    {
        ScopedPrincipal const vera{"vera"};
        static_cast<void>(dispatcher.dispatch("SigningModel", "SetSigningPassword", *holder,
                                              R"({"current":"","next":"correct horse"})"));
        static_cast<void>(dispatcher.dispatch(
            "SigningModel", "SignRecord", *holder,
            R"({"record":"WS-1","meaning":"Reviewed","reason":"Checked","password":"correct horse"})"));
        CHECK_THROWS_AS(dispatcher.dispatch(
                            "SigningModel", "SignRecord", *holder,
                            R"({"record":"WS-1","meaning":"Reviewed","reason":"Checked","password":"wrong horse"})"),
                        lims::ValidationError);
    }
    morph::ladder::testkit::storageOwner().drain();
    auto const entries = log->entries();
    REQUIRE(entries.size() == 3);
    CHECK(entries.at(0).payload == R"({"current":"[secret]","next":"[secret]"})");
    for (std::size_t const signing : {1U, 2U}) {
        CHECK(entries.at(signing).payload ==
              R"({"record":"WS-1","meaning":"Reviewed","reason":"Checked","password":"[secret]"})");
    }
    CHECK(entries.at(1).outcome == morph::journal::Outcome::Succeeded);
    CHECK(entries.at(2).outcome == morph::journal::Outcome::Failed);
    for (auto const& entry : entries) {
        CHECK(entry.redacted);
        CHECK(entry.principal == "vera");
        CHECK_FALSE(morph::journal::toJson(entry).contains("horse"));
    }
}

// Failure halfway: the signature's insert fails after the password was checked. Nothing is stored, and the attempt
// the check claimed is given back by the right password, so the signer is not one attempt nearer the lock.
TEST_CASE("signing: a signature that cannot be stored leaves no signature and no lost attempt", "[lims][signing]") {
    SigningFixture const fixture;
    ScopedPrincipal const anna{"anna"};
    lims::SigningModel signing;
    static_cast<void>(signing.execute(lims::SetSigningPassword{.current = "", .next = kPassword}));
    {
        lims::test::FailingStatements const failing{"org_signatures", "INSERT", "injected: disk full"};
        CHECK_THROWS(signWith(kPassword));
    }
    CHECK(signing.execute(lims::ListSignatures{.record = "WS-1"}).signatures.empty());
    CHECK(signing.execute(lims::GetSigningStatus{}).attemptsLeft == lims::kSigningAttempts);
}

// Mutation: derive with the count new passwords get rather than the stored one (the old password stops verifying).
TEST_CASE("signing: a password keeps the iteration count it was stored with", "[lims][signing]") {
    SigningFixture const fixture;
    CHECK(lims::kSigningIterations == 600'000);
    ScopedPrincipal const anna{"anna"};
    lims::SigningModel signing;
    static_cast<void>(signing.execute(lims::SetSigningPassword{.current = "", .next = kPassword}));
    auto const stored = credentialRow("anna");
    REQUIRE(stored.has_value());
    if (!stored) {
        return;
    }
    CHECK(stored->iterations.Value() == SigningFixture::kTestIterations);
    // The count for new passwords rises; the stored password still signs, and a new one gets the new count.
    lims::SigningModel::useIterations(2'000);
    CHECK(signWith(kPassword).empty());
    CHECK(signing.execute(lims::GetSigningStatus{}).attemptsLeft == lims::kSigningAttempts);
    static_cast<void>(signing.execute(lims::SetSigningPassword{.current = kPassword, .next = "a longer one"}));
    auto const changed = credentialRow("anna");
    REQUIRE(changed.has_value());
    if (!changed) {
        return;
    }
    CHECK(changed->iterations.Value() == 2'000);
    CHECK(signWith("a longer one").empty());
}
