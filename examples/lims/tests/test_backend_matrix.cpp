// SPDX-License-Identifier: Apache-2.0
//
// The backend-mode matrix (examples/TESTING.md, "The dual-mode fixture"):
// one test body, run against `Mode::Local`, `Mode::LocalSingleThread` and
// `Mode::Socket`, so a model that works in-process is proven to work over a
// real socket against a real `RemoteServer` too.
//
// This is also the only place this rung's *keyed* wiring is exercised through
// a `Bridge` at all. The model suites construct `SampleModel` directly and
// call `execute()`, which never touches `ActionKeyTraits` — so the
// `ActionKeyTraits<OpenSample>` (payload-keyed) and
// `ActionKeyTraits<RegisterSample>` (result-keyed) declarations that
// `BRIDGE_MODEL_KEY`/`BRIDGE_KEY_FROM_RESULT` generate in sample_model.hpp
// were, until this file, compiled but never run.
//
// Socket mode needs a *verifying* authorizer: with a non-authenticating one,
// `RemoteServer` clears `Context::principal` before dispatch rather than
// passing the client's unverified claim through, and every mutating action in
// this rung then refuses with `EmptyPrincipalError`. `lims::auth::
// LimsAuthorizer` is that authorizer, so the matrix runs it end-to-end
// against a real server rather than only unit-testing its policy.

#include <Lightweight/DataMapper/DataMapper.hpp>
#include <algorithm>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <exception>
#include <filesystem>
#include <memory>
#include <morph/core/action_guard.hpp>
#include <morph/core/backend.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/logger.hpp>
#include <morph/core/model.hpp>
#include <morph/journal/file_action_log.hpp>
#include <morph/offline/offline_queue.hpp>
#include <morph/qt/qt_executor.hpp>
#include <morph/session/session.hpp>
#include <morph/session/session_auth.hpp>
#include <morph/util/rational.hpp>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "lims/app/lims_authorizer.hpp"
#include "lims/lab/models/analysis_catalog_model.hpp"
#include "lims/lab/models/sample_model.hpp"
#include "lims/lab/offline/field_outbox.hpp"
#include "lims/org/core/errors.hpp"
#include "lims/org/db/org_entity.hpp"
#include "lims/org/models/org_model.hpp"
#include "lims_test_support.hpp"
#include "testkit/backend_rig.hpp"
#include "testkit/db_fixture.hpp"
#include "testkit/pump.hpp"
#include "testkit/storage_owner.hpp"

using morph::bridge::AllowShared;
using morph::bridge::BridgeHandler;
using morph::ladder::testkit::awaitQt;
using morph::ladder::testkit::BackendRig;
using morph::ladder::testkit::DbFixture;
using morph::ladder::testkit::Mode;
using morph::math::DecimalPlaces;
using morph::math::Denominator;
using morph::math::Numerator;
using morph::math::Rational;

namespace {

constexpr std::string_view kSecret = "lims-matrix-test-secret-at-least-32-bytes";

/// @brief An exact rational at @p places decimal places.
/// @param num Numerator.
/// @param den Denominator.
/// @param places Decimal-precision tag.
/// @return The canonical rational.
[[nodiscard]] Rational exact(std::int64_t num, std::int64_t den, std::uint32_t places) {
    return Rational{Numerator{num}, Denominator{den}, DecimalPlaces{places}};
}

/// @brief A signed session `Context` for @p principal.
/// @param issuer The issuer to mint with.
/// @param principal The identity to name in the claims.
/// @return The context, ready for `Bridge::setDefaultSession`.
[[nodiscard]] morph::session::Context tokenContextFor(const morph::session::TokenIssuer& issuer,
                                                      std::string principal) {
    morph::session::Context ctx;
    ctx.principal = principal;
    ctx.token = issuer.issue(morph::session::SessionToken{
        .principal = std::move(principal), .issuedAtMs = 0, .expiresAtMs = 4102444800000, .roles = {}});
    return ctx;
}

/// @brief This rung's real authorizer, wired to the same role assignments
///        the models read.
/// @return The authorizer, for `BackendRig`'s `Socket` mode.
[[nodiscard]] std::shared_ptr<lims::auth::LimsAuthorizer> makeAuthorizer() {
    return std::make_shared<lims::auth::LimsAuthorizer>(
        std::string{kSecret}, [](std::string_view principal) { return lims::OrgModel::rolesAnywhere(principal); });
}

}  // namespace

TEST_CASE("SampleModel over the full backend-mode matrix: register, attach, transition, capture", "[lims][matrix]") {
    const auto mode = GENERATE(Mode::Local, Mode::LocalSingleThread, Mode::Socket);
    CAPTURE(mode);
    lims::test::LabFixture fixture;

    BackendRig rig{mode, 1, makeAuthorizer()};
    const morph::session::TokenIssuer issuer{std::string{kSecret}, morph::session::hmacSha256};
    rig.bridge(0).setDefaultSession(tokenContextFor(issuer, "alice"));

    // A catalogue entry, through a plain handler on the unkeyed model.
    auto catalog = rig.client<lims::AnalysisCatalogModel>(0);
    const auto nitrate = awaitQt(
        catalog.execute(lims::DefineAnalysis{.name = "Nitrate", .canonicalUnit = "mg_per_L", .decimalPlaces = 3}));
    REQUIRE(nitrate.versionId.hasValue());

    // `RegisterClient` carries no key at all, so it needs a plain handler:
    // an `AllowShared` one is not bound until something attaches it.
    auto creator = rig.client<lims::SampleModel>(0);
    const auto client = awaitQt(creator.execute(lims::RegisterClient{.name = "Waterworks Ltd"}));
    REQUIRE(client.clientId.hasValue());

    // `RegisterSample` is *result*-keyed: the framework runs it on an
    // anonymous instance and promotes that instance to the id the result
    // names, so this shared handler is attached to the new sample by the time
    // the completion resolves. Nothing in the model suites exercises this —
    // they construct the model directly.
    BridgeHandler<lims::SampleModel, AllowShared> handler{rig.bridge(0), rig.executor()};
    const auto registered = awaitQt(handler.execute(
        lims::RegisterSample{.siteId = lims::test::seededSite(), .clientId = client.clientId, .reference = "WW-1"}));
    REQUIRE(registered.id.hasValue());
    CHECK(registered.state == lims::SampleState::Registered);

    // Key-less actions on the same handler must now land on that instance.
    // Before the result-keyed promotion above they would have had nothing to
    // run against.
    CHECK(awaitQt(handler.execute(lims::ReceiveSample{})).state == lims::SampleState::Received);
    CHECK(awaitQt(handler.execute(lims::StartWork{})).state == lims::SampleState::InProgress);

    const auto captured = awaitQt(handler.execute(lims::CaptureConcentration{
        .analysisVersionId = nitrate.versionId, .value = lims::Concentration{exact(12, 5, 3)}}));
    REQUIRE(captured.value.hasValue());
    CHECK((*captured.value).numerator == 12);
    // The reading is attributed to the *authenticated* principal. In Socket
    // mode that is the token's, established by LimsAuthorizer::authenticate —
    // not the client's claim.
    CHECK(captured.capturedBy == "alice");

    const auto listed = awaitQt(handler.execute(lims::ListResults{}));
    REQUIRE(listed.results.size() == 1);
}

// Mutation: attach the log to the holder as well as the model (each action is then written twice), or leave the
// sample registration without a log (the trail is then empty).
TEST_CASE("The server's sample log records a sample action once, and the trail reads it back on the log's owner",
          "[lims][audit]") {
    lims::test::LabFixture const fixture;
    // As the server wires it: one file log on the main thread's executor, attached through the registration.
    morph::qt::QtExecutor journalOwner;
    auto const path = std::filesystem::temp_directory_path() / "lims_sample_actions_wiring_test.jsonl";
    std::filesystem::remove(path);
    auto const log = std::make_shared<morph::journal::FileActionLog>(journalOwner, path);
    lims::attachSampleLog(log);
    struct Detach {
        Detach() = default;
        Detach(Detach const&) = delete;
        Detach(Detach&&) = delete;
        Detach& operator=(Detach const&) = delete;
        Detach& operator=(Detach&&) = delete;
        ~Detach() { lims::attachSampleLog(nullptr); }
    } const detach;

    // Over a socket, as the server runs: its instances are built by the registration. A typed handler bound to a
    // local backend builds its model with the default factory and never reads the registration.
    BackendRig rig{Mode::Socket, 1, makeAuthorizer()};
    const morph::session::TokenIssuer issuer{std::string{kSecret}, morph::session::hmacSha256};
    rig.bridge(0).setDefaultSession(tokenContextFor(issuer, "alice"));
    auto creator = rig.client<lims::SampleModel>(0);
    const auto client = awaitQt(creator.execute(lims::RegisterClient{.name = "Waterworks Ltd"}));
    BridgeHandler<lims::SampleModel, AllowShared> handler{rig.bridge(0), rig.executor()};
    const auto registered = awaitQt(handler.execute(
        lims::RegisterSample{.siteId = lims::test::seededSite(), .clientId = client.clientId, .reference = "AU-1"}));
    REQUIRE(registered.id.hasValue());
    CHECK(awaitQt(handler.execute(lims::ReceiveSample{})).state == lims::SampleState::Received);

    const auto trail = awaitQt(handler.execute(lims::GetAuditTrail{}));
    const auto named = [](std::vector<lims::AuditStep> const& steps, std::string_view action) {
        return std::ranges::count_if(steps, [action](lims::AuditStep const& step) { return step.action == action; });
    };
    CHECK(named(trail.steps, "RegisterSample") == 1);
    CHECK(named(trail.steps, "ReceiveSample") == 1);

    // The file holds each action once: the holder wrote nothing beside the model.
    std::vector<morph::journal::LogEntry> written;
    REQUIRE(morph::ladder::testkit::pumpUntil([&] {
        written = log->entries();
        return std::ranges::count_if(written, [](morph::journal::LogEntry const& entry) {
                   return entry.actionType == "ReceiveSample";
               }) > 0;
    }));
    CHECK(std::ranges::count_if(written, [](morph::journal::LogEntry const& entry) {
              return entry.actionType == "ReceiveSample";
          }) == 1);
    CHECK(std::ranges::count_if(written, [](morph::journal::LogEntry const& entry) {
              return entry.actionType == "RegisterSample";
          }) == 1);
}

TEST_CASE("A payload-keyed OpenSample attaches a fresh handler in every mode", "[lims][matrix]") {
    const auto mode = GENERATE(Mode::Local, Mode::LocalSingleThread, Mode::Socket);
    CAPTURE(mode);
    lims::test::LabFixture fixture;

    BackendRig rig{mode, 1, makeAuthorizer()};
    const morph::session::TokenIssuer issuer{std::string{kSecret}, morph::session::hmacSha256};
    rig.bridge(0).setDefaultSession(tokenContextFor(issuer, "alice"));

    auto creator = rig.client<lims::SampleModel>(0);
    const auto client = awaitQt(creator.execute(lims::RegisterClient{.name = "Waterworks Ltd"}));
    const auto registered = awaitQt(creator.execute(
        lims::RegisterSample{.siteId = lims::test::seededSite(), .clientId = client.clientId, .reference = "WW-2"}));

    // A *different*, freshly built handler attaches by id — the payload-keyed
    // path, through `ActionKeyTraits<OpenSample>`.
    BridgeHandler<lims::SampleModel, AllowShared> office{rig.bridge(0), rig.executor()};
    const auto opened = awaitQt(office.execute(lims::OpenSample{.sampleId = registered.id}));
    CHECK(opened.id == registered.id);
    CHECK(opened.reference == "WW-2");

    // And key-less actions on it now act on that sample.
    CHECK(awaitQt(office.execute(lims::ReceiveSample{})).state == lims::SampleState::Received);
    CHECK(awaitQt(office.execute(lims::GetSample{})).state == lims::SampleState::Received);
}

TEST_CASE("OrgModel over the full backend-mode matrix: a company, its site and a sample registered there",
          "[lims][matrix][org]") {
    const auto mode = GENERATE(Mode::Local, Mode::LocalSingleThread, Mode::Socket);
    CAPTURE(mode);
    DbFixture fixture;
    lims::test::grant("alice", lims::LimsRole::Supervisor);

    BackendRig rig{mode, 1, makeAuthorizer()};
    const morph::session::TokenIssuer issuer{std::string{kSecret}, morph::session::hmacSha256};
    rig.bridge(0).setDefaultSession(tokenContextFor(issuer, "alice"));

    auto org = rig.client<lims::OrgModel>(0);
    const auto company = awaitQt(org.execute(lims::CreateCompany{
        .name = "Osaka branch", .baseCurrency = lims::CurrencyCode::JPY, .fiscalYearStart = lims::Month::April}));
    REQUIRE(company.id.hasValue());
    const auto site = awaitQt(org.execute(lims::CreateSite{.companyId = company.id, .name = "Osaka lab"}));
    REQUIRE(site.id.hasValue());
    CHECK(site.companyId == company.id);

    const auto companies = awaitQt(org.execute(lims::ListCompanies{})).companies;
    REQUIRE(companies.size() == 2);
    CHECK(companies.back().id == company.id);
    CHECK(companies.back().baseCurrency == lims::CurrencyCode::JPY);
    CHECK(companies.back().fiscalYearStart == lims::Month::April);
    const auto sites = awaitQt(org.execute(lims::ListSites{})).sites;
    REQUIRE(sites.size() == 2);
    CHECK(sites.back().id == site.id);
    CHECK(sites.back().companyId == company.id);

    auto bench = rig.client<lims::SampleModel>(0);
    const auto client = awaitQt(bench.execute(lims::RegisterClient{.name = "Waterworks Ltd"}));
    const auto registered = awaitQt(
        bench.execute(lims::RegisterSample{.siteId = site.id, .clientId = client.clientId, .reference = "OS-1"}));
    CHECK(registered.siteId == site.id);
}

TEST_CASE("OrgModel over the full backend-mode matrix: assign, list and revoke a role", "[lims][matrix][org][roles]") {
    const auto mode = GENERATE(Mode::Local, Mode::LocalSingleThread, Mode::Socket);
    CAPTURE(mode);
    DbFixture fixture;
    // The server edge refuses AssignRole to a caller holding no supervisor role, and does not mirror the model's
    // bootstrap carve-out, so alice is appointed before the rig starts.
    lims::test::grant("alice", lims::LimsRole::Supervisor);

    BackendRig rig{mode, 1, makeAuthorizer()};
    const morph::session::TokenIssuer issuer{std::string{kSecret}, morph::session::hmacSha256};
    rig.bridge(0).setDefaultSession(tokenContextFor(issuer, "alice"));

    auto org = rig.client<lims::OrgModel>(0);
    const auto bob = awaitQt(org.execute(lims::AssignRole{
        .principal = "bob", .role = lims::LimsRole::Verifier, .company = {}, .site = lims::test::seededSite()}));
    REQUIRE(bob.id.hasValue());
    CHECK(bob.scopeKind == lims::ScopeKind::Site);
    CHECK(bob.site == lims::test::seededSite());
    CHECK_FALSE(bob.company.hasValue());
    CHECK(bob.grantedBy == "alice");

    const auto assignments = awaitQt(org.execute(lims::ListRoleAssignments{})).assignments;
    REQUIRE(assignments.size() == 3);
    CHECK(assignments.back().id == bob.id);
    CHECK(assignments.back().principal == "bob");
    CHECK(assignments.back().role == lims::LimsRole::Verifier);

    const auto users = awaitQt(org.execute(lims::ListUsers{})).users;
    REQUIRE(users.size() == 3);
    CHECK(users[0].id == "alice");
    CHECK(users[1].id == "bob");
    CHECK(users[1].roles == std::vector<lims::LimsRole>{lims::LimsRole::Verifier});
    CHECK(users[2].id == "lab-supervisor");

    CHECK(awaitQt(org.execute(lims::RevokeRole{.assignmentId = bob.id})).assignmentId == bob.id);
    CHECK(awaitQt(org.execute(lims::ListRoleAssignments{})).assignments.size() == 2);
    CHECK(lims::OrgModel::rolesAnywhere("bob").empty());
}

// Mutation: make Amount's wire form drop its decimal places (the listed limit comes back at the wrong scale); let
// the edge and the model both accept bob (his limit is overwritten with 1).
TEST_CASE("OrgModel over the full backend-mode matrix: a supervisor sets a value limit, a non-supervisor is refused",
          "[lims][matrix][org][limits]") {
    const auto mode = GENERATE(Mode::Local, Mode::LocalSingleThread, Mode::Socket);
    CAPTURE(mode);
    DbFixture fixture;
    lims::test::grant("alice", lims::LimsRole::Supervisor);
    lims::test::grant("bob", lims::LimsRole::InvoiceApprover);

    // One bridge, its session switched between settled calls: in the in-process modes BackendRig hands every client
    // index the same bridge, so a second index would not keep alice and bob apart.
    BackendRig rig{mode, 1, makeAuthorizer()};
    const morph::session::TokenIssuer issuer{std::string{kSecret}, morph::session::hmacSha256};
    rig.bridge(0).setDefaultSession(tokenContextFor(issuer, "alice"));
    auto org = rig.client<lims::OrgModel>(0);
    const auto set = awaitQt(org.execute(
        lims::SetValueLimit{.principal = "bob",
                            .company = lims::test::seededCompany(),
                            .limit = lims::Amount{morph::math::Rational{12345, morph::math::DecimalPlaces{2}}},
                            .role = lims::LimsRole::InvoiceApprover}));
    CHECK(set.principal == "bob");
    CHECK(set.setBy == "alice");

    const auto listed = awaitQt(org.execute(lims::ListValueLimits{})).limits;
    REQUIRE(listed.size() == 1);
    CHECK(listed.front().id == set.id);
    CHECK(*listed.front().limit == morph::math::Rational{12345, morph::math::DecimalPlaces{2}});
    CHECK((*listed.front().limit).getDecimalPlaces() == morph::math::DecimalPlaces{2});

    rig.bridge(0).setDefaultSession(tokenContextFor(issuer, "bob"));
    // The socket server's edge refuses bob before the model sees the request; the in-process modes have no edge, so
    // the model's own refusal answers.
    const std::string refusal = mode == Mode::Socket ? "unauthorized" : "does not hold the supervisor role";
    CHECK_THROWS_WITH(awaitQt(org.execute(lims::SetValueLimit{
                          .principal = "bob",
                          .company = lims::test::seededCompany(),
                          .limit = lims::Amount{morph::math::Rational{1, morph::math::DecimalPlaces{2}}},
                          .role = lims::LimsRole::InvoiceApprover})),
                      Catch::Matchers::ContainsSubstring(refusal));
    CHECK(lims::OrgModel::valueLimit("bob", lims::test::seededCompany(), lims::LimsRole::InvoiceApprover) ==
          morph::math::Rational{12345, morph::math::DecimalPlaces{2}});
}

// The server answers an exception from the authorizer with an error reply carrying a reference, and logs the text
// under that reference. The authorizer's role lookup is a lambda of its own, so a message only that lambda throws can
// only have come from authorize(): the model reads roles through OrgModel::rolesAnywhere and never sees it. Mutation:
// authorize() catches the exception and returns true (the request reaches the model, which refuses bob with its own
// reply, and nothing is logged under a reference with the lookup's text).
TEST_CASE("A role lookup that throws inside authorize() fails the request cleanly and the server keeps serving",
          "[lims][matrix][org][roles][socket-only]") {
    lims::test::LabFixture fixture;
    lims::test::grant("alice", lims::LimsRole::Supervisor);
    lims::test::grant("bob", lims::LimsRole::Verifier);

    auto const authorizer = std::make_shared<lims::auth::LimsAuthorizer>(
        std::string{kSecret}, [](std::string_view principal) -> std::vector<lims::LimsRole> {
            if (principal == "bob") {
                throw std::runtime_error{"authorizer lookup failed for bob"};
            }
            return lims::OrgModel::rolesAnywhere(principal);
        });
    std::mutex logMtx;
    std::vector<std::string> logged;
    morph::log::ScopedLoggerOverride const logCapture{
        [&logMtx, &logged](morph::log::LogLevel /*level*/, std::string_view line) {
            std::scoped_lock const lock{logMtx};
            logged.emplace_back(line);
        },
        morph::log::LogLevel::debug};
    BackendRig rig{Mode::Socket, 2, authorizer};
    const morph::session::TokenIssuer issuer{std::string{kSecret}, morph::session::hmacSha256};
    rig.bridge(0).setDefaultSession(tokenContextFor(issuer, "bob"));
    rig.bridge(1).setDefaultSession(tokenContextFor(issuer, "alice"));

    // bob's role-gated request makes the server run the lookup inside authorize().
    auto asBob = rig.client<lims::OrgModel>(0);
    std::string failure;
    try {
        static_cast<void>(awaitQt(asBob.execute(lims::AssignRole{.principal = "bob",
                                                                 .role = lims::LimsRole::Analyst,
                                                                 .company = lims::test::seededCompany(),
                                                                 .site = {}})));
    } catch (std::exception const& error) {
        failure = error.what();
    }
    // The client reads a reference, never the lookup's text; the server's log holds the text under it.
    REQUIRE(failure.starts_with("internal error (reference "));
    CHECK_FALSE(failure.contains("lookup failed"));
    std::string const reference = failure.substr(std::string_view{"internal error (reference "}.size(), 16);
    {
        std::scoped_lock const lock{logMtx};
        CHECK(std::ranges::any_of(logged, [&reference](std::string const& line) {
            return line.contains(reference) && line.contains("authorizer lookup failed for bob");
        }));
    }

    // The same connection and another one both keep being served.
    CHECK(awaitQt(asBob.execute(lims::ListCompanies{})).companies.size() == 1);
    auto asAlice = rig.client<lims::OrgModel>(1);
    const auto carol = awaitQt(asAlice.execute(lims::AssignRole{
        .principal = "carol", .role = lims::LimsRole::Analyst, .company = lims::test::seededCompany(), .site = {}}));
    CHECK(carol.principal == "carol");
}

TEST_CASE("Two connections attached to one sample share the instance", "[lims][matrix][socket-only]") {
    // Socket mode only: it is the only mode with a server-side shared-instance
    // directory, which is the thing under test here rather than mere
    // cross-handler sharing inside one process.
    lims::test::LabFixture fixture;
    BackendRig rig{Mode::Socket, 2, makeAuthorizer()};
    const morph::session::TokenIssuer issuer{std::string{kSecret}, morph::session::hmacSha256};
    rig.bridge(0).setDefaultSession(tokenContextFor(issuer, "alice"));
    rig.bridge(1).setDefaultSession(tokenContextFor(issuer, "bob"));

    auto creator = rig.client<lims::SampleModel>(0);
    const auto client = awaitQt(creator.execute(lims::RegisterClient{.name = "Waterworks Ltd"}));
    const auto registered = awaitQt(creator.execute(
        lims::RegisterSample{.siteId = lims::test::seededSite(), .clientId = client.clientId, .reference = "WW-3"}));

    BridgeHandler<lims::SampleModel, AllowShared> bench{rig.bridge(0), rig.executor()};
    BridgeHandler<lims::SampleModel, AllowShared> office{rig.bridge(1), rig.executor()};
    awaitQt(bench.execute(lims::OpenSample{.sampleId = registered.id}));
    awaitQt(office.execute(lims::OpenSample{.sampleId = registered.id}));

    // The bench moves the sample; the office sees it without re-attaching.
    awaitQt(bench.execute(lims::ReceiveSample{}));
    const auto seenByOffice = awaitQt(office.execute(lims::GetSample{}));
    CHECK(seenByOffice.state == lims::SampleState::Received);
    CHECK(*seenByOffice.version == *registered.version + 1);
}

TEST_CASE("An offline capture replays through the bridge under its operator's own session",
          "[lims][matrix][offline]") {
    // §7's supported replay path, driven the way a reconnecting client
    // actually drives it: the client drains its own queue and re-dispatches
    // each item as an ordinary action through its authenticated `Bridge`.
    // That is what makes `QueuedCapture`'s `capturedBy` check mean anything —
    // see this rung's README §7 decision for why the framework's own
    // `onBackendChanged()` drain cannot carry a session.
    const auto mode = GENERATE(Mode::Local, Mode::LocalSingleThread, Mode::Socket);
    CAPTURE(mode);
    lims::test::LabFixture fixture;

    BackendRig rig{mode, 1, makeAuthorizer()};
    const morph::session::TokenIssuer issuer{std::string{kSecret}, morph::session::hmacSha256};
    rig.bridge(0).setDefaultSession(tokenContextFor(issuer, "fiona"));

    auto catalog = rig.client<lims::AnalysisCatalogModel>(0);
    const auto nitrate = awaitQt(
        catalog.execute(lims::DefineAnalysis{.name = "Nitrate", .canonicalUnit = "mg_per_L", .decimalPlaces = 3}));

    auto creator = rig.client<lims::SampleModel>(0);
    const auto client = awaitQt(creator.execute(lims::RegisterClient{.name = "Waterworks Ltd"}));
    BridgeHandler<lims::SampleModel, AllowShared> handler{rig.bridge(0), rig.executor()};
    const auto registered = awaitQt(handler.execute(
        lims::RegisterSample{.siteId = lims::test::seededSite(), .clientId = client.clientId, .reference = "WW-4"}));
    awaitQt(handler.execute(lims::ReceiveSample{}));
    const auto atWork = awaitQt(handler.execute(lims::StartWork{}));

    // Out in the field: two edits queued against the version the client last
    // saw, chained so the second builds on the first.
    auto queue = std::make_shared<morph::offline::InMemoryOfflineQueue>(morph::ladder::testkit::storageOwner());
    lims::offline::FieldOutbox outbox{queue, "fiona"};
    outbox.observe(atWork);
    outbox.enqueue(atWork.id, lims::CaptureConcentration{.analysisVersionId = nitrate.versionId,
                                                         .value = lims::Concentration{exact(12, 5, 3)}});
    outbox.enqueue(atWork.id, lims::CaptureConcentration{.analysisVersionId = nitrate.versionId,
                                                         .value = lims::Concentration{exact(13, 5, 3)}});

    // Reconnect: drain and re-dispatch. Every item goes through the same
    // authenticated bridge every other action uses.
    for (const auto& item : queue->drain()) {
        const auto queued = morph::model::ActionTraits<lims::QueuedCapture>::fromJson(item.payload);
        const auto outcome = awaitQt(handler.execute(queued));
        CHECK(outcome.outcome == lims::ReplayOutcome::Applied);
        queue->markDone(item.id);
    }
    CHECK(queue->size() == 0);

    const auto listed = awaitQt(handler.execute(lims::ListResults{}));
    REQUIRE(listed.results.size() == 1);
    // The second edit won, and it is attributed to the field operator.
    CHECK((*listed.results[0].value).numerator == 13);
    CHECK(listed.results[0].capturedBy == "fiona");
    CHECK(awaitQt(handler.execute(lims::ListConflicts{})).conflicts.empty());
}

TEST_CASE("A queued capture replayed as the wrong operator is refused over the wire too", "[lims][matrix][offline]") {
    lims::test::LabFixture fixture;
    // Mallory holds a role, so the operator check is what refuses the replay, not the role check in front of it.
    lims::test::grant("mallory", lims::LimsRole::Analyst);
    BackendRig rig{Mode::Socket, 1, makeAuthorizer()};
    const morph::session::TokenIssuer issuer{std::string{kSecret}, morph::session::hmacSha256};
    // The bridge is authenticated as *mallory*, and the queued item claims
    // *fiona*. In Socket mode the principal the model sees is the token's, so
    // this is the check working against a real server rather than against a
    // thread-local a test set.
    rig.bridge(0).setDefaultSession(tokenContextFor(issuer, "mallory"));

    auto catalog = rig.client<lims::AnalysisCatalogModel>(0);
    const auto nitrate = awaitQt(
        catalog.execute(lims::DefineAnalysis{.name = "Nitrate", .canonicalUnit = "mg_per_L", .decimalPlaces = 3}));
    auto creator = rig.client<lims::SampleModel>(0);
    const auto client = awaitQt(creator.execute(lims::RegisterClient{.name = "Waterworks Ltd"}));
    BridgeHandler<lims::SampleModel, AllowShared> handler{rig.bridge(0), rig.executor()};
    const auto registered = awaitQt(handler.execute(
        lims::RegisterSample{.siteId = lims::test::seededSite(), .clientId = client.clientId, .reference = "WW-5"}));
    awaitQt(handler.execute(lims::ReceiveSample{}));
    const auto atWork = awaitQt(handler.execute(lims::StartWork{}));

    auto queue = std::make_shared<morph::offline::InMemoryOfflineQueue>(morph::ladder::testkit::storageOwner());
    lims::offline::FieldOutbox outbox{queue, "fiona"};
    outbox.observe(atWork);
    const auto queued =
        outbox.enqueue(atWork.id, lims::CaptureConcentration{.analysisVersionId = nitrate.versionId,
                                                             .value = lims::Concentration{exact(12, 5, 3)}});

    CHECK_THROWS_WITH(awaitQt(handler.execute(queued)),
                      Catch::Matchers::ContainsSubstring("replay must run as the capturing operator"));
    CHECK(awaitQt(handler.execute(lims::ListResults{})).results.empty());
}

// ── The framework's own onBackendChanged() drain ───────────────────────────

TEST_CASE("onBackendChanged fires on switchBackend, and fails closed with no session",
          "[lims][matrix][offline][finding]") {
    // `docs/spec/offline/offline.md` names `Model::onBackendChanged()` as the
    // replay seam for outcomes richer than success/failure — conflicts,
    // merges, discards. `SampleModel` implements it, and the §7 suite drives
    // it by calling it directly from inside a `ScopedPrincipal`.
    //
    // This case drives it the way the *framework* does: `switchBackend()`
    // posts it onto the new model's own strand. There is no session there —
    // `morph::session::current()` is a thread-local established by the
    // dispatcher during an `execute`, and a posted `onBackendChanged` is not
    // an execute. So every queued item is refused for want of a principal.
    //
    // That is the behaviour this case pins, and it is the *right* behaviour
    // for this rung: a lab reading replayed with no identified author is
    // exactly what the README calls disqualifying. But it does mean the
    // framework's own replay seam cannot carry an authenticated replay, which
    // is why §7's supported path is the re-dispatch above.
    lims::test::LabFixture fixture;

    // The model drains the queue on its strand, synchronously, so the queue
    // belongs to the one thread the new backend runs its models on.
    morph::exec::ThreadPoolExecutor after{1};
    auto queue = std::make_shared<morph::offline::InMemoryOfflineQueue>(after);
    lims::SampleId sampleId;
    lims::AnalysisVersionId versionId;
    {
        const morph::session::Context ctx{.principal = "fiona"};
        const morph::session::detail::ScopedContext scope{ctx};
        lims::AnalysisCatalogModel catalog;
        versionId =
            catalog.execute(lims::DefineAnalysis{.name = "Nitrate", .canonicalUnit = "mg_per_L", .decimalPlaces = 3})
                .versionId;
        lims::SampleModel setup;
        const auto client = setup.execute(lims::RegisterClient{.name = "Waterworks Ltd"});
        const auto sample = setup.execute(lims::RegisterSample{
            .siteId = lims::test::seededSite(), .clientId = client.clientId, .reference = "WW-6"});
        setup.execute(lims::ReceiveSample{});
        const auto atWork = setup.execute(lims::StartWork{});
        sampleId = atWork.id;

        lims::offline::FieldOutbox outbox{queue, "fiona"};
        outbox.observe(atWork);
        outbox.enqueue(atWork.id, lims::CaptureConcentration{.analysisVersionId = versionId,
                                                             .value = lims::Concentration{exact(12, 5, 3)}});
    }
    REQUIRE(queue->size() == 1);

    // A binding whose factory hands the model the queue — the public
    // `Bridge::registerHandler(binding)` seam, and the only way an
    // application can inject a dependency into a registry-constructed model.
    auto binding = std::make_shared<morph::bridge::detail::HandlerBinding>();
    binding->typeId = std::string{morph::model::ModelTraits<lims::SampleModel>::typeId()};
    binding->modelFactory = [queue]() -> std::unique_ptr<morph::model::detail::IModelHolder> {
        auto holder = std::make_unique<morph::model::detail::ModelHolder<lims::SampleModel>>();
        holder->model.attachOfflineQueue(queue);
        return holder;
    };

    morph::exec::ThreadPoolExecutor before{1};
    morph::ladder::testkit::detail::QtDrivenMainThreadExecutor callbackExecutor;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(before), callbackExecutor};
    morph::bridge::BridgeHandler<lims::SampleModel> handler{bridge, &callbackExecutor, binding};

    bridge.switchBackend(std::make_unique<morph::backend::LocalBackend>(after));

    // The drain is posted, so wait for it rather than assuming it finished.
    // Asked on the queue's owner, between the model's tasks there.
    std::atomic<std::size_t> pending{1};
    std::atomic<bool> asking{false};
    auto askPending = [&] {
        if (asking.exchange(true)) {
            return;  // one question at a time
        }
        auto answer = std::make_shared<morph::async::Completion<std::size_t>>(queue->size(callbackExecutor));
        callbackExecutor.post([answer, &pending, &asking] {
            answer->then([&pending, &asking](std::size_t n) {
                pending = n;
                asking = false;
            });
        });
    };
    REQUIRE(morph::ladder::testkit::pumpUntil([&] {
        askPending();
        return pending.load() == 0;
    }));

    // Every item was `markDone`d — the queue does not block — but nothing was
    // applied, because nothing could say who was applying it.
    lims::SampleModel reader;
    {
        const morph::session::Context ctx{.principal = "fiona"};
        const morph::session::detail::ScopedContext scope{ctx};
        reader.execute(lims::OpenSample{.sampleId = sampleId});
        CHECK(reader.execute(lims::ListResults{}).results.empty());
        // Nor was it turned into a conflict a human is asked to resolve: a
        // refusal for want of an author is not a data conflict.
        CHECK(reader.execute(lims::ListConflicts{}).conflicts.empty());
    }
}
