// SPDX-License-Identifier: Apache-2.0

// The server side of the UI service: the registry's refusals and the bundle it
// builds, and UiService's three kinds with their gates, the catalog filter and
// the fetch rules. The client and the end-to-end compatibility and security
// cases are in test_ui_service_client.cpp.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <morph/core/logger.hpp>
#include <morph/core/wire.hpp>
#include <morph/session/session.hpp>
#include <morph/ui/author.hpp>
#include <morph/ui/bundle.hpp>
#include <morph/ui/chat/panel.hpp>
#include <morph/ui/document.hpp>
#include <morph/ui/service.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "ui_service_support.hpp"

using morph::ui::CatalogEntry;
using morph::ui::contentHash;
using morph::ui::UiRegistry;
using morph::ui::UiService;
using morph::wire::Envelope;
using uiservice::entry;

namespace {

UiRegistry emptyRegistry() { return UiRegistry{morph::ui::ApplicationInfo{.id = "app", .version = "1"}}; }

/// The reason a registry refusal carries, or a marker when it was accepted.
template <typename Result>
std::string refused(Result const& result) {
    if (result) {
        return "<accepted>";
    }
    return result.error().reason;
}

/// A request of @p kind from @p principal.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the principal, then the body.
Envelope request(std::string_view kind, std::string principal, std::string body = {}) {
    Envelope env;
    env.kind = std::string{kind};
    env.callId = 42;
    env.session.principal = std::move(principal);
    env.body = std::move(body);
    return env;
}

/// Asks @p service and decodes its reply.
Envelope ask(UiService& service, morph::session::IAuthorizer const& authorizer, Envelope const& env) {
    return morph::wire::decode(service.handle(env, authorizer));
}

std::string fetchBody(std::string const& hash) { return R"({"hash":")" + hash + R"("})"; }

std::string helloBody(std::vector<std::string> const& vocabularies) {
    std::string out = R"({"vocabularies":[)";
    for (std::size_t index = 0; index < vocabularies.size(); ++index) {
        out += (index == 0 ? "\"" : ",\"") + vocabularies[index] + "\"";
    }
    return out + "]}";
}

std::vector<std::string> ids(morph::ui::CatalogReply const& reply) {
    std::vector<std::string> out;
    out.reserve(reply.entries.size());
    for (CatalogEntry const& listed : reply.entries) {
        out.push_back(listed.id);
    }
    return out;
}

CatalogEntry const& listed(morph::ui::CatalogReply const& reply, std::string_view id) {
    auto const found = std::ranges::find(reply.entries, id, &CatalogEntry::id);
    REQUIRE(found != reply.entries.end());
    return *found;
}

}  // namespace

// ── The registry ────────────────────────────────────────────────────────────

TEST_CASE("UiRegistry builds a manifest of every file, sorted, with its digest", "[ui-service][registry]") {
    auto const bundle = uiservice::bundle();
    auto const manifest = morph::ui::parseManifest(bundle->manifest);
    REQUIRE(manifest);
    REQUIRE(manifest->application == "lims");
    REQUIRE(manifest->version == "1.4.0");
    REQUIRE(bundle->digest == contentHash(bundle->manifest));
    std::vector<std::string> listedFiles;
    for (auto const& file : manifest->files) {
        listedFiles.push_back(file.kind + ":" + file.id);
        REQUIRE(bundle->files.at(file.hash).bytes.size() == file.size);
        REQUIRE(contentHash(bundle->files.at(file.hash).bytes) == file.hash);
    }
    REQUIRE(listedFiles == std::vector<std::string>{"app:app", "component:Chart", "screen:auth.login",
                                                    "screen:lims.report", "screen:lims.results", "screen:lims.verify",
                                                    "theme:default"});
    REQUIRE(manifest->find("screen", "auth.login")->isPublic);
    REQUIRE(bundle->files.at(bundle->digest).bytes == bundle->manifest);
    REQUIRE(bundle->vocabularies == std::vector<std::string>{"expr/1", "ui-theme/1", "ui/1"});
    REQUIRE(bundle->screens.size() == 6U);
}

TEST_CASE("UiRegistry's digest is a function of the files alone", "[ui-service][registry]") {
    auto const first = uiservice::bundle();
    auto const second = uiservice::bundle();
    REQUIRE(first->digest == second->digest);
    REQUIRE(first->manifest == second->manifest);

    UiRegistry changed = uiservice::registry();
    // One changed byte, inside the token's value so the theme stays a valid token file.
    std::string theme{uiservice::kTheme};
    theme.replace(theme.find("#00aa66"), 7, "#00aa67");
    REQUIRE(changed.addFile(uiservice::file(morph::ui::kThemeFile, "changed", theme)));
    auto const rebuilt = changed.build();
    REQUIRE(rebuilt);
    REQUIRE((*rebuilt)->digest != first->digest);
}

TEST_CASE("UiRegistry names every action and model type a document names, at any scope", "[ui-service][registry]") {
    auto const bundle = uiservice::bundle();
    auto const verify = std::ranges::find(bundle->screens, std::string{"lims.verify"},
                                          [](morph::ui::ServedScreen const& screen) { return screen.entry.id; });
    REQUIRE(verify != bundle->screens.end());
    REQUIRE(verify->topQueries ==
            std::vector<morph::ui::ActionRef>{{.modelType = "Lims_Sample", .action = "Lims_Pending"}});
    REQUIRE(verify->actions ==
            std::vector<morph::ui::ActionRef>{{.modelType = "Lims_Audit", .action = "Lims_Trail"},
                                              {.modelType = "Lims_Sample", .action = "Lims_Pending"},
                                              {.modelType = "Lims_Sample", .action = "Lims_Verify"}});
    REQUIRE(verify->modelTypes == std::vector<std::string>{"Lims_Audit", "Lims_Sample"});
    REQUIRE(bundle->appActions == std::vector<morph::ui::ActionRef>{{.modelType = "Prefs", .action = "Prefs_Get"}});
    REQUIRE(bundle->allActions.size() == 8U);
    REQUIRE(bundle->models->size() == 4U);
    REQUIRE(bundle->actions->at("Auth_Login").credential);
}

TEST_CASE("UiRegistry names the actions and model types a component's fallback names", "[ui-service][registry]") {
    UiRegistry registry = uiservice::registry();
    std::string const screen =
        R"({"vocab":"ui/1","id":"lims.fallback","components":{"Chart":{"qml":")" +
        morph::ui::contentHash(uiservice::kChart) +
        R"(","props":{},"fallback":{"kind":"column","children":[{"kind":"forEach","rows":{"lit":[]},)"
        R"("key":{"row":"id"},"scope":{"models":{"audit":{"type":"Lims_Audit","instance":"private"}},)"
        R"("queries":{"trail":{"model":"audit","action":"Lims_Trail"}}},)"
        R"("children":[{"kind":"text","text":"r"}]}]}}},"view":{"kind":"text","text":"x"}})";
    REQUIRE(registry.addScreen(uiservice::entry("lims.fallback"), screen));
    auto const built = registry.build();
    REQUIRE(built);
    auto const served = std::ranges::find((*built)->screens, std::string{"lims.fallback"},
                                          [](morph::ui::ServedScreen const& one) { return one.entry.id; });
    REQUIRE(served != (*built)->screens.end());
    CHECK(served->actions == std::vector<morph::ui::ActionRef>{{.modelType = "Lims_Audit", .action = "Lims_Trail"}});
    CHECK(served->modelTypes == std::vector<std::string>{"Lims_Audit"});
}

TEST_CASE("UiRegistry without catalog lookups serves no facts", "[ui-service][registry]") {
    auto const built = uiservice::registry(morph::ui::Catalog{}).build();
    REQUIRE(built);
    REQUIRE_FALSE((*built)->models);
    REQUIRE_FALSE((*built)->actions);
}

TEST_CASE("UiRegistry::addScreen refuses what it cannot serve", "[ui-service][registry]") {
    UiRegistry registry = emptyRegistry();
    std::string const results{uiservice::kResults};
    REQUIRE(registry.addScreen(entry("lims.results"), results));

    SECTION("an entry without an id") {
        REQUIRE(refused(registry.addScreen(entry(""), results)) == "a catalog entry has an id");
    }
    SECTION("an id longer than the bound") {
        REQUIRE(refused(registry.addScreen(entry(std::string(257, 'x')), results)) ==
                "a catalog entry id is longer than 256 bytes");
    }
    SECTION("an unknown whenDenied") {
        REQUIRE(refused(registry.addScreen(entry("x", "grey"), results)) ==
                "`whenDenied` is `hide` or `disable`, not `grey`");
    }
    SECTION("an id registered twice") {
        REQUIRE(refused(registry.addScreen(entry("lims.results"), results)) ==
                "a catalog entry with this id is registered");
    }
    SECTION("the chat panel's id") {
        std::string const panel = R"({"vocab":"ui/1","id":"morph.chat","view":{"kind":"text","text":"x"}})";
        REQUIRE(refused(registry.addScreen(entry(std::string{morph::ui::chat::kChatPanelId}), panel)) ==
                "the id `morph.chat` is the chat panel's");
        CatalogEntry host = entry(std::string{morph::ui::chat::kChatPanelId});
        host.host = "Chat";
        REQUIRE(refused(registry.addEntry(host)) == "the id `morph.chat` is the chat panel's");
    }
    SECTION("a host screen") {
        CatalogEntry host = entry("lims.other");
        host.host = "Other";
        REQUIRE(refused(registry.addScreen(host, results)) ==
                "a host screen has no document; it is added with addEntry");
    }
    SECTION("a document the loader refuses") {
        auto const result = registry.addScreen(entry("t"), R"({"vocab":"ui/1","id":"t","view":{"kind":"nope"}})");
        REQUIRE_FALSE(result);
        REQUIRE(result.error().document == "t");
        REQUIRE(result.error().path == "/view/kind");
    }
    SECTION("a document with an unknown must-understand key") {
        auto const result = registry.addScreen(
            entry("t"), R"({"vocab":"ui/1","id":"t","!signed":true,"view":{"kind":"text","text":"x"}})");
        REQUIRE_FALSE(result);
        REQUIRE(result.error().reason == "the must-understand key `!signed` is not part of ui/1");
    }
    SECTION("an entry that is not the document's") {
        REQUIRE(refused(registry.addScreen(entry("other"), results)) ==
                "the entry's id is not the document's id `lims.results`");
    }
    SECTION("the app document") {
        REQUIRE(refused(registry.addScreen(entry("app"), std::string{uiservice::kApp})) ==
                "the app document is added with addFile");
    }
    SECTION("a document larger than the bound") {
        std::string big = R"({"vocab":"ui/1","id":"big","view":{"kind":"text","text":")";
        big += std::string(morph::ui::kMaxFileBytes, 'x') + R"("}})";
        REQUIRE(refused(registry.addScreen(entry("big"), big)) == "the file is larger than 4194304 bytes");
    }
}

TEST_CASE("UiRegistry::addEntry lists only host screens and unavailable ones", "[ui-service][registry]") {
    UiRegistry registry = emptyRegistry();
    REQUIRE(refused(registry.addEntry(entry("plain"))) ==
            "an entry without a document is a host screen or unavailable");
    CatalogEntry host = entry("scan");
    host.host = "Scanner";
    REQUIRE(registry.addEntry(host));
    REQUIRE(refused(registry.addEntry(host)) == "a catalog entry with this id is registered");
    REQUIRE(refused(registry.addEntry(entry("x", "maybe"))) == "`whenDenied` is `hide` or `disable`, not `maybe`");
}

TEST_CASE("UiRegistry::addFile refuses what it cannot serve", "[ui-service][registry]") {
    UiRegistry registry = emptyRegistry();
    REQUIRE(refused(registry.addFile(uiservice::file(morph::ui::kScreenFile, "s", "{}"))) ==
            "a file is an app document, a theme, a message catalogue, a component or an icon, not `screen`");
    REQUIRE(refused(registry.addFile(uiservice::file(morph::ui::kThemeFile, "", "{}"))) == "a file has an id");
    REQUIRE(refused(registry.addFile(uiservice::file(morph::ui::kThemeFile, std::string(257, 't'), "{}"))) ==
            "a file id is longer than 256 bytes");
    REQUIRE(registry.addFile(uiservice::file(morph::ui::kThemeFile, "dark", "{}")));
    REQUIRE(registry.addFile(uiservice::file(morph::ui::kThemeFile, "light", "{}")));
    REQUIRE(refused(registry.addFile(uiservice::file(morph::ui::kThemeFile, "dark", "{}"))) ==
            "the theme `dark` is already added");
    REQUIRE(registry.addFile(uiservice::file(morph::ui::kComponentFile, "dark", "Item {}")));
    REQUIRE(refused(registry.addFile(
                uiservice::file(morph::ui::kMessagesFile, "en", std::string(morph::ui::kMaxFileBytes + 1, 'm')))) ==
            "the file is larger than 4194304 bytes");
    // Within the file bound, but six bytes on the wire for each control byte.
    REQUIRE(refused(registry.addFile(
                uiservice::file(morph::ui::kMessagesFile, "de", std::string(morph::ui::kMaxFileBytes, '\x01')))) ==
            "the file does not fit one envelope once escaped");
    auto const notJson = registry.addFile(uiservice::file(morph::ui::kAppFile, "app", "{"));
    REQUIRE_FALSE(notJson);
    REQUIRE(notJson.error().reason.starts_with("not JSON"));
    REQUIRE(refused(registry.addFile(uiservice::file(
                morph::ui::kAppFile, "app", R"({"vocab":"ui/1","id":"t","view":{"kind":"text","text":"x"}})"))) ==
            "the app document's id is `app`");
}

// Spec rule: a file is admitted exactly when the `ok` reply carrying it fits `kMaxEnvelopeBytes` whatever call id the
// request carries. The reply's size is measured here by encoding it with the widest call id. Mutation: measure the
// reply with call id 0 (the file one byte over is admitted, and a reply to a request with a long call id overflows).
TEST_CASE("UiRegistry admits a file exactly when its reply fits one envelope with any call id",
          "[ui-service][registry]") {
    auto const replyBytes = [](std::string const& body) {
        return morph::wire::encode(morph::wire::makeOk(std::numeric_limits<std::uint64_t>::max(), body)).size();
    };
    // A control byte is six bytes on the wire, so a file inside kMaxFileBytes reaches the envelope bound.
    std::size_t const frame = replyBytes("y") - 1;
    std::size_t const room = morph::wire::kMaxEnvelopeBytes - frame;
    std::string const atBound = std::string(room / 6, '\x01') + std::string(room % 6, 'y');
    REQUIRE(atBound.size() <= morph::ui::kMaxFileBytes);
    REQUIRE(replyBytes(atBound) == morph::wire::kMaxEnvelopeBytes);

    UiRegistry registry = emptyRegistry();
    REQUIRE(refused(registry.addFile(uiservice::file(morph::ui::kComponentFile, "fits", atBound))) == "<accepted>");
    REQUIRE(refused(registry.addFile(uiservice::file(morph::ui::kComponentFile, "over", atBound + "y"))) ==
            "the file does not fit one envelope once escaped");
    REQUIRE(refused(registry.addFile(uiservice::file(morph::ui::kComponentFile, "quote", "\"" + atBound))) ==
            "the file does not fit one envelope once escaped");
}

// Spec rule: the registry's computed reply size and `wire::encode`'s output agree on every body. `wire::encode` owns
// the escaping; the arithmetic is a second copy of it, so this feeds both the same inputs. Mutation: count a control
// byte as two bytes, or `"` as one (a single-byte body disagrees).
TEST_CASE("okReplyBytes agrees with wire::encode on every byte and on awkward bodies", "[ui-service][registry]") {
    auto const encoded = [](std::string const& body) {
        return morph::wire::encode(morph::wire::makeOk(std::numeric_limits<std::uint64_t>::max(), body)).size();
    };
    for (int byte = 0; byte < 256; ++byte) {
        std::string const body(1, static_cast<char>(byte));
        CAPTURE(byte);
        CHECK(morph::ui::detail::okReplyBytes(body) == encoded(body));
    }
    std::vector<std::string> const bodies{
        "",
        R"("\"\\)",
        std::string("a\0b", 3),
        "\xc3\xa9\xe4\xb8\xad\xf0\x9f\x98\x80",
        "\xff\xfe\xc3\x80\x80",
        "\x7f\x1f\x01\n\r\t\b\f\x0b",
        "</script>\u2028",
        R"({"vocab":"ui/1","text":"a \"quoted\" \\ path\n"})",
        std::string(1000, '\x01') + "\"",
        std::string(morph::ui::kMaxFileBytes, 'a'),
        std::string(morph::ui::kMaxFileBytes, '\x01'),
    };
    for (std::string const& body : bodies) {
        CAPTURE(body.size());
        CHECK(morph::ui::detail::okReplyBytes(body) == encoded(body));
    }
}

namespace {

// How many questions a catalog was asked: every validation of a document asks its catalog about the models and
// actions it names, so a registration that asks none beyond a fixed set validated nothing more.
struct Questions {
    std::size_t asked = 0;
};

morph::ui::Catalog counted(morph::ui::Catalog const& inner, std::shared_ptr<Questions> const& questions) {
    morph::ui::Catalog out;
    out.model = [inner, questions](std::string_view typeId) {
        ++questions->asked;
        return inner.model(typeId);
    };
    out.action = [inner, questions](std::string_view actionId) {
        ++questions->asked;
        return inner.action(actionId);
    };
    return out;
}

std::size_t recordedQuestions(morph::ui::LoadRecord const& record) {
    return record.models.size() + record.actions.size() + record.schemas.size() + record.views.size() +
           record.wizards.size();
}

struct Recorded {
    std::shared_ptr<morph::ui::LoadRecord> record = std::make_shared<morph::ui::LoadRecord>();
    morph::ui::Document document;
};

Recorded recordedLoad(std::string const& text, morph::ui::Catalog catalog) {
    Recorded out;
    out.record->text = text;
    auto loaded =
        morph::ui::loadDocumentText(text, {.catalog = morph::ui::recordingCatalog(std::move(catalog), out.record)});
    REQUIRE(loaded);
    out.document = std::move(*loaded);
    return out;
}

// NOLINTNEXTLINE(bugprone-throwing-static-initialization,cert-err58-cpp): built from literals; a throw fails the run at load.
morph::ui::ApplicationInfo const kApplication{.id = "lims", .version = "1.4.0"};

}  // namespace

// Spec rule: a screen added with the document an earlier load of the same text gave, against a catalog that answered
// every question as the registry's does, is not loaded again; the registry asks each recorded question once and
// nothing else. Mutation: always load the text in addScreenImpl (the registry asks the load's questions, more than
// the record holds).
TEST_CASE("UiRegistry adds an already loaded screen without loading it again", "[ui-service][registry]") {
    std::string const text{uiservice::kVerify};
    Recorded const earlier = recordedLoad(text, uiservice::facts());
    REQUIRE(recordedQuestions(*earlier.record) > 0);

    auto const loading = std::make_shared<Questions>();
    UiRegistry plain{kApplication, counted(uiservice::facts(), loading)};
    REQUIRE(plain.addScreen(entry("lims.verify"), text));

    auto const sharing = std::make_shared<Questions>();
    UiRegistry shared{kApplication, counted(uiservice::facts(), sharing)};
    REQUIRE(shared.addScreen(entry("lims.verify"), text, earlier.document, *earlier.record));

    CHECK(sharing->asked == recordedQuestions(*earlier.record));
    CHECK(loading->asked > sharing->asked);
    // The bundle is the same either way.
    auto const fromLoad = plain.build();
    auto const fromShare = shared.build();
    REQUIRE(fromLoad);
    REQUIRE(fromShare);
    CHECK((*fromLoad)->digest == (*fromShare)->digest);
    REQUIRE((*fromShare)->screens.size() == 1U);
    CHECK((*fromShare)->screens.front().topQueries == (*fromLoad)->screens.front().topQueries);
    CHECK((*fromShare)->screens.front().actions == (*fromLoad)->screens.front().actions);
    CHECK((*fromShare)->screens.front().modelTypes == (*fromLoad)->screens.front().modelTypes);
}

// Spec rule: when the earlier load would not repeat, the registry loads the text itself, and the outcome is exactly
// `addScreen(entry, text)`'s. Mutation: in loadRepeats, skip comparing the answers (the first section accepts what the
// plain registration refuses), the text (the second refuses the report), or the lookups (the third's loadRepeats
// holds).
TEST_CASE("UiRegistry loads an already loaded screen again when its catalog answers differently",
          "[ui-service][registry]") {
    std::string const verify{uiservice::kVerify};
    Recorded const earlier = recordedLoad(verify, uiservice::facts());

    SECTION("a question answered differently") {
        morph::ui::Catalog withoutTrail = uiservice::facts();
        withoutTrail.action = [inner = withoutTrail.action](std::string_view actionId) {
            return actionId == "Lims_Trail" ? std::nullopt : inner(actionId);
        };
        UiRegistry plain{kApplication, withoutTrail};
        UiRegistry shared{kApplication, withoutTrail};
        auto const loaded = plain.addScreen(entry("lims.verify"), verify);
        auto const sharedOutcome = shared.addScreen(entry("lims.verify"), verify, earlier.document, *earlier.record);
        REQUIRE_FALSE(loaded);
        REQUIRE_FALSE(sharedOutcome);
        CHECK(sharedOutcome.error().message() == loaded.error().message());
    }
    SECTION("another text") {
        std::string const report{uiservice::kReport};
        UiRegistry shared{kApplication, uiservice::facts()};
        // Taken at its word, the earlier document's id would not be this entry's.
        REQUIRE(shared.addScreen(entry("lims.report"), report, earlier.document, *earlier.record));
        auto const built = shared.build();
        REQUIRE(built);
        CHECK((*built)->screens.front().hash == contentHash(report));
        CHECK((*built)->screens.front().topQueries.front().action == "Lims_Report");
    }
    SECTION("a lookup on one side only") {
        morph::ui::Catalog withSchemas = uiservice::facts();
        withSchemas.schema = [](std::string_view /*actionId*/) { return std::optional<std::string>{}; };
        REQUIRE_FALSE(morph::ui::loadRepeats(*earlier.record, verify, withSchemas));
        // The form node needs a schema the catalog now says is missing.
        UiRegistry plain{kApplication, withSchemas};
        UiRegistry shared{kApplication, withSchemas};
        auto const loaded = plain.addScreen(entry("lims.verify"), verify);
        auto const sharedOutcome = shared.addScreen(entry("lims.verify"), verify, earlier.document, *earlier.record);
        CHECK(sharedOutcome.has_value() == loaded.has_value());
        if (!loaded) {
            CHECK(sharedOutcome.error().message() == loaded.error().message());
        }
    }
}

// Spec rule: an authoring registration records its load, and against the catalog it gathered the record repeats, so a
// `UiRegistry` built over that catalog takes the registered screen without loading it. Mutation: leave the record
// unset in ScreenRegistry::add.
TEST_CASE("ScreenRegistry records the load a UiRegistry over its catalog can take", "[ui-service][registry]") {
    morph::ui::author::ScreenRegistry screens;
    auto const added = screens.add(morph::ui::author::screen(
        "plain", [](morph::ui::author::Scope&) { return morph::ui::author::text({.text = "x"}); }));
    REQUIRE(added);
    morph::ui::author::RegisteredScreen const& registered = **added;
    REQUIRE(registered.record != nullptr);
    CHECK(registered.record->text == registered.text);
    CHECK(morph::ui::loadRepeats(*registered.record, registered.text, screens.catalog()));
    UiRegistry served{kApplication, screens.catalog()};
    CHECK(served.addScreen(entry("plain"), registered.text, registered.document, *registered.record));
}

namespace {

/// A table over `Lims_List`, which asks the catalog for the action's schema.
constexpr std::string_view kPaged =
    R"({"vocab":"ui/1","id":"lims.paged","models":{"sample":{"type":"Lims_Sample"}},)"
    R"("view":{"kind":"table","id":"list","model":"sample","action":"Lims_List","key":{"row":"id"},)"
    R"("columns":[{"id":"id"},{"id":"name"}]}})";

/// `kPaged` with its columns in the other order.
constexpr std::string_view kPagedReordered =
    R"({"vocab":"ui/1","id":"lims.paged","models":{"sample":{"type":"Lims_Sample"}},)"
    R"("view":{"kind":"table","id":"list","model":"sample","action":"Lims_List","key":{"row":"id"},)"
    R"("columns":[{"id":"name"},{"id":"id"}]}})";

/// A request schema with one query member marked `x-table`.
constexpr std::string_view kPagedSchema =
    R"({"type":"object","properties":{"query":{"type":"object","x-table":true}}})";

/// The fixture's facts, with @p schema as `Lims_List`'s schema.
morph::ui::Catalog withListSchema(std::string schema) {
    morph::ui::Catalog catalog = uiservice::facts();
    catalog.schema = [schema = std::move(schema)](std::string_view actionId) -> std::optional<std::string> {
        return actionId == "Lims_List" ? std::optional<std::string>{schema} : std::nullopt;
    };
    return catalog;
}

}  // namespace

// Spec rule: a served screen keeps the document its registry loaded, or the earlier load the registry took, with the
// record of that load. Mutation: leave `document` and `record` unset in addScreenImpl.
TEST_CASE("UiRegistry keeps each screen's document with the record of its load", "[ui-service][registry]") {
    std::string const text{kPaged};
    morph::ui::Catalog const catalog = withListSchema(std::string{kPagedSchema});
    auto const keptBy = [&text](UiRegistry& served) {
        auto const built = served.build();
        REQUIRE(built);
        REQUIRE((*built)->screens.size() == 1U);
        morph::ui::ServedScreen const& screen = (*built)->screens.front();
        REQUIRE(screen.document != nullptr);
        REQUIRE(screen.record != nullptr);
        CHECK(screen.document->id == "lims.paged");
        CHECK(screen.record->text == text);
        CHECK(screen.record->hasSchema);
        CHECK(screen.record->schemas.contains("Lims_List"));
    };
    SECTION("its own load") {
        UiRegistry served{kApplication, catalog};
        REQUIRE(served.addScreen(entry("lims.paged"), text));
        keptBy(served);
    }
    SECTION("an earlier load it takes") {
        Recorded const earlier = recordedLoad(text, catalog);
        UiRegistry served{kApplication, catalog};
        REQUIRE(served.addScreen(entry("lims.paged"), text, earlier.document, *earlier.record));
        keptBy(served);
    }
    SECTION("an entry without a document keeps none") {
        UiRegistry served{kApplication, catalog};
        CatalogEntry host = entry("lims.scanner");
        host.host = "Scanner";
        REQUIRE(served.addEntry(host));
        auto const built = served.build();
        REQUIRE(built);
        CHECK((*built)->screens.front().document == nullptr);
        CHECK((*built)->screens.front().record == nullptr);
    }
}

// Spec rule: `servedDocument` answers the kept document only when the text is the recorded one and the catalog has the
// same lookups and answers every recorded question the same way, a schema byte for byte; otherwise the text is loaded
// again. Mutation: in servedDocument, answer the kept document without asking loadRepeats (another text, another
// schema and a missing schema lookup are answered it).
TEST_CASE("servedDocument takes the registry's load only when loading the text would repeat it",
          "[ui-service][registry]") {
    std::string const text{kPaged};
    std::string const schema{kPagedSchema};
    UiRegistry served{kApplication, withListSchema(schema)};
    REQUIRE(served.addScreen(entry("lims.paged"), text));
    auto const built = served.build();
    REQUIRE(built);
    std::shared_ptr<morph::ui::Document const> const kept = (*built)->screens.front().document;
    REQUIRE(kept != nullptr);

    CHECK(morph::ui::servedDocument(**built, "lims.paged", text, withListSchema(schema)) == kept);
    CHECK(morph::ui::servedDocument(**built, "lims.paged", std::string{kPagedReordered}, withListSchema(schema)) ==
          nullptr);
    // Answers are compared byte for byte, so the same schema spaced otherwise is another answer; a client and a
    // registration read schemas through actionSchemas so that they never differ this way.
    std::string const spaced{R"({"type": "object","properties":{"query":{"type":"object","x-table":true}}})"};
    CHECK(morph::ui::servedDocument(**built, "lims.paged", text, withListSchema(spaced)) == nullptr);
    // A schema the table cannot page through: loading again refuses the screen.
    std::string const unpaged{R"({"type":"object","properties":{"query":{"type":"object"}}})"};
    CHECK(morph::ui::servedDocument(**built, "lims.paged", text, withListSchema(unpaged)) == nullptr);
    CHECK_FALSE(morph::ui::loadDocumentText(text, {.catalog = withListSchema(unpaged)}));
    CHECK(morph::ui::servedDocument(**built, "lims.paged", text, uiservice::facts()) == nullptr);
    CHECK(morph::ui::servedDocument(**built, "lims.other", text, withListSchema(schema)) == nullptr);
}

// Spec rule: `actionSchemas` writes each action's schema again as compact JSON, so the same schema with other spacing
// or escaping reads as the same bytes. Mutation: answer the document's whole text for each action.
TEST_CASE("actionSchemas reads every spelling of a schema as the same bytes", "[ui-service][registry]") {
    auto const compact = morph::ui::actionSchemas("{\"A\":{\"type\":\"object\",\"title\":\"\xc3\xa9\"},\"B\":{}}");
    auto const spaced =
        morph::ui::actionSchemas("{ \"A\" : { \"type\" : \"object\", \"title\" : \"\\u00e9\" },\n\"B\": { } }");
    CHECK(compact == spaced);
    CHECK(compact.size() == 2U);
    CHECK(morph::ui::actionSchemas("[1]").empty());
    CHECK(morph::ui::actionSchemas("not json").empty());
}

TEST_CASE("UiRegistry::build refuses a bundle it cannot serve", "[ui-service][registry]") {
    std::string const chart = "Rectangle {}";
    std::string const screen =
        R"({"vocab":"ui/1","id":"chart","components":{"Chart":{"qml":")" + contentHash(chart) +
        R"(","props":{},"fallback":{"kind":"text","text":"chart"}},)"
        R"("Grid":{"host":"ResultGrid","version":2,"props":{},"fallback":{"kind":"text","text":"grid"}}},)"
        R"("view":{"kind":"text","text":"x"}})";

    SECTION("a delivered component that is not in the bundle") {
        UiRegistry registry = emptyRegistry();
        REQUIRE(registry.addScreen(entry("chart"), screen));
        auto const built = registry.build();
        REQUIRE_FALSE(built);
        REQUIRE(built.error().document == "chart");
        REQUIRE(built.error().path == "/components/Chart/qml");
        REQUIRE(built.error().reason == "the delivered component is not in the bundle");
        REQUIRE(registry.addFile(uiservice::file(morph::ui::kComponentFile, "Chart", chart)));
        REQUIRE(registry.build());
    }
    SECTION("more files than the bound") {
        UiRegistry registry = emptyRegistry();
        for (std::size_t index = 0; index <= morph::ui::kMaxBundleFiles; ++index) {
            CatalogEntry later = entry("e" + std::to_string(index));
            later.available = false;
            REQUIRE(registry.addEntry(later));
        }
        REQUIRE(refused(registry.build()) == "the bundle holds more than 4096 files or entries");
    }
    SECTION("more files and entries together than the bound") {
        UiRegistry registry = emptyRegistry();
        for (std::size_t index = 0; index < morph::ui::kMaxBundleFiles; ++index) {
            CatalogEntry later = entry("e" + std::to_string(index));
            later.available = false;
            REQUIRE(registry.addEntry(later));
        }
        REQUIRE(registry.addFile(uiservice::file(morph::ui::kThemeFile, "t", "{}")));
        REQUIRE(refused(registry.build()) == "the bundle holds more than 4096 files or entries");
    }
    SECTION("a vocabulary longer than the bound") {
        UiRegistry registry = emptyRegistry();
        registry.requireVocabulary(std::string(257, 'v'));
        REQUIRE(refused(registry.build()) == "a vocabulary is longer than 256 bytes");
    }
}

// ── The service ─────────────────────────────────────────────────────────────

TEST_CASE("UiService serves the four ui kinds and nothing else", "[ui-service]") {
    UiService const service{uiservice::bundle()};
    REQUIRE(service.serves("ui-hello"));
    REQUIRE(service.serves("ui-catalog"));
    REQUIRE(service.serves("ui-fetch"));
    REQUIRE(service.serves("ui-evaluate"));
    REQUIRE_FALSE(service.serves("ui-file"));
    REQUIRE_FALSE(service.serves("hello"));
    REQUIRE_THROWS_AS(UiService{nullptr}, std::invalid_argument);
}

TEST_CASE("ui-hello names the application and the digest, and refuses a client missing a vocabulary", "[ui-service]") {
    auto const bundle = uiservice::bundle();
    UiService service{bundle};
    auto const authorizer = uiservice::authorizer();

    SECTION("a client that speaks every vocabulary") {
        Envelope const reply =
            ask(service, *authorizer, request("ui-hello", "", helloBody({"ui/1", "expr/1", "ui-theme/1", "files/1"})));
        REQUIRE(reply.kind == "ok");
        REQUIRE(reply.callId == 42U);
        auto const hello = morph::ui::parseHelloReply(reply.body);
        REQUIRE(hello);
        REQUIRE(hello->application == "lims");
        REQUIRE(hello->version == "1.4.0");
        REQUIRE(hello->digest == bundle->digest);
        REQUIRE(hello->vocabularies == bundle->vocabularies);
    }
    SECTION("a client missing vocabularies is told which") {
        Envelope const reply = ask(service, *authorizer, request("ui-hello", "", helloBody({"ui/1"})));
        REQUIRE(reply.kind == "err");
        REQUIRE(reply.message == "missing vocabulary: expr/1, ui-theme/1");
    }
    SECTION("a refused gate") {
        authorizer->denied[""].insert({"ui", "hello"});
        Envelope const reply = ask(service, *authorizer, request("ui-hello", "", helloBody({"ui/1"})));
        REQUIRE(reply.kind == "err");
        REQUIRE(reply.message == "unauthorized");
    }
    SECTION("a body it cannot read") {
        Envelope const reply = ask(service, *authorizer, request("ui-hello", "", R"({"!push":true})"));
        REQUIRE(reply.kind == "err");
        REQUIRE(reply.message == "the must-understand key `!push` in the ui-hello request is not understood");
    }
}

// Spec rule: `reply` and `handle` agree, byte for byte once encoded, on every kind, answered or refused: `handle` is
// `reply` encoded, so an in-process caller that skips the envelope sees exactly what a remote one decodes. Mutation:
// let `reply` keep the request's call id off its answer (every case disagrees).
TEST_CASE("UiService::reply is the envelope handle encodes, for every kind", "[ui-service]") {
    auto const bundle = uiservice::bundle();
    UiService service{bundle};
    auto const authorizer = uiservice::authorizer();
    std::vector<Envelope> const requests{
        request("ui-hello", "vera", helloBody({"ui/1", "expr/1", "ui-theme/1"})),
        request("ui-hello", "vera", helloBody({"ui/1"})),
        request("ui-hello", "", helloBody({"ui/1", "expr/1", "ui-theme/1"})),
        request("ui-hello", "vera", "{"),
        request("ui-catalog", "vera"),
        request("ui-catalog", "tech"),
        request("ui-catalog", ""),
        request("ui-fetch", "vera", fetchBody(bundle->digest)),
        request("ui-fetch", "vera", fetchBody(contentHash("missing"))),
        request("ui-fetch", "vera", "not json"),
        request("ui-evaluate", "vera"),
        request("ui-texts", "vera"),
        request("ui-file", "vera", R"({"op":"begin"})"),
    };
    for (Envelope const& asked : requests) {
        CAPTURE(asked.kind, asked.session.principal, asked.body);
        Envelope const answered = service.reply(asked, *authorizer);
        CHECK(answered.callId == asked.callId);
        CHECK(morph::wire::encode(answered) == service.handle(asked, *authorizer));
    }
}

TEST_CASE("ui-catalog is filtered for the principal", "[ui-service][catalog]") {
    UiService service{uiservice::bundle()};
    auto const authorizer = uiservice::authorizer();

    SECTION("a verifier sees every screen") {
        Envelope const reply = ask(service, *authorizer, request("ui-catalog", "vera"));
        REQUIRE(reply.kind == "ok");
        auto const catalog = morph::ui::parseCatalogReply(reply.body);
        REQUIRE(catalog);
        REQUIRE(ids(*catalog) == std::vector<std::string>{"lims.results", "lims.verify", "lims.report", "auth.login",
                                                          "lims.scanner", "lims.billing"});
        REQUIRE(listed(*catalog, "lims.report").available);
        REQUIRE_FALSE(listed(*catalog, "lims.billing").available);
        REQUIRE(listed(*catalog, "lims.billing").reason == "coming in 2.0");
        REQUIRE(listed(*catalog, "lims.scanner").host == "Scanner");
        REQUIRE(catalog->permitted.size() == 8U);
        REQUIRE(catalog->models->contains("Lims_Audit"));
        REQUIRE(catalog->actions->contains("Lims_Verify"));
    }
    SECTION("a technician does not see what it may not run") {
        Envelope const reply = ask(service, *authorizer, request("ui-catalog", "tech"));
        auto const catalog = morph::ui::parseCatalogReply(reply.body);
        REQUIRE(catalog);
        // lims.verify hides; lims.report is listed disabled, as `denied`.
        REQUIRE(ids(*catalog) ==
                std::vector<std::string>{"lims.results", "lims.report", "auth.login", "lims.scanner", "lims.billing"});
        REQUIRE_FALSE(listed(*catalog, "lims.report").available);
        REQUIRE(listed(*catalog, "lims.report").reason == "denied");
        REQUIRE(std::ranges::find(catalog->permitted, "Lims_Verify") == catalog->permitted.end());
        REQUIRE(std::ranges::find(catalog->permitted, "Lims_List") != catalog->permitted.end());
        // The facts cover only the documents it may fetch.
        REQUIRE_FALSE(catalog->models->contains("Lims_Audit"));
        REQUIRE_FALSE(catalog->actions->contains("Lims_Report"));
        REQUIRE(catalog->actions->contains("Auth_Login"));
        REQUIRE(catalog->actions->contains("Prefs_Get"));
    }
    SECTION("a refused gate") {
        Envelope const reply = ask(service, *authorizer, request("ui-catalog", ""));
        REQUIRE(reply.kind == "err");
        REQUIRE(reply.message == "unauthorized");
    }
    SECTION("a bundle without facts sends none") {
        auto const built = uiservice::registry(morph::ui::Catalog{}).build();
        REQUIRE(built);
        UiService bare{*built};
        auto const catalog = morph::ui::parseCatalogReply(ask(bare, *authorizer, request("ui-catalog", "vera")).body);
        REQUIRE(catalog);
        REQUIRE_FALSE(catalog->models);
        REQUIRE_FALSE(catalog->actions);
    }
}

TEST_CASE("ui-fetch serves a file by its hash, behind its gate", "[ui-service][fetch]") {
    auto const bundle = uiservice::bundle();
    UiService service{bundle};
    auto const authorizer = uiservice::authorizer();
    auto const manifest = morph::ui::parseManifest(bundle->manifest);
    REQUIRE(manifest);
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a manifest is keyed by kind, then id.
    auto hashOf = [&](std::string_view kind, std::string_view id) { return manifest->find(kind, id)->hash; };

    SECTION("the manifest, by the digest, before sign-in") {
        Envelope const reply = ask(service, *authorizer, request("ui-fetch", "", fetchBody(bundle->digest)));
        REQUIRE(reply.kind == "ok");
        REQUIRE(reply.body == bundle->manifest);
    }
    SECTION("a public screen and a public theme, before sign-in") {
        Envelope const login =
            ask(service, *authorizer, request("ui-fetch", "", fetchBody(hashOf("screen", "auth.login"))));
        REQUIRE(login.kind == "ok");
        REQUIRE(login.body == uiservice::kLogin);
        Envelope const theme =
            ask(service, *authorizer, request("ui-fetch", "", fetchBody(hashOf("theme", "default"))));
        REQUIRE(theme.body == uiservice::kTheme);
    }
    SECTION("a public file behind a refused ui-hello gate") {
        authorizer->denied[""].insert({"ui", "hello"});
        Envelope const reply = ask(service, *authorizer, request("ui-fetch", "", fetchBody(bundle->digest)));
        REQUIRE(reply.message == "unauthorized");
    }
    SECTION("a screen that is not public, before sign-in") {
        std::vector<std::string> lines;
        morph::log::ScopedLoggerOverride const logs{
            [&lines](morph::log::LogLevel, std::string_view message) { lines.emplace_back(message); }};
        std::string const hash = hashOf("screen", "lims.results");
        Envelope const reply = ask(service, *authorizer, request("ui-fetch", "", fetchBody(hash)));
        REQUIRE(reply.kind == "err");
        REQUIRE(reply.message == "unauthorized");
        // A refused fetch is logged at debug, with the hash and the reason.
        REQUIRE(std::ranges::any_of(lines, [&hash](std::string const& line) {
            return line.starts_with("[ui-fetch]") && line.contains(hash) && line.contains("refused: unauthorized");
        }));
    }
    SECTION("a screen, signed in") {
        Envelope const reply =
            ask(service, *authorizer, request("ui-fetch", "tech", fetchBody(hashOf("screen", "lims.results"))));
        REQUIRE(reply.kind == "ok");
        REQUIRE(reply.body == uiservice::kResults);
    }
    SECTION("the app document, signed in") {
        Envelope const reply = ask(service, *authorizer, request("ui-fetch", "tech", fetchBody(hashOf("app", "app"))));
        REQUIRE(reply.body == uiservice::kApp);
    }
    SECTION("a screen the catalog hides or disables for the principal") {
        for (std::string_view const id : {"lims.verify", "lims.report"}) {
            Envelope const reply =
                ask(service, *authorizer, request("ui-fetch", "tech", fetchBody(hashOf("screen", id))));
            REQUIRE(reply.kind == "err");
            REQUIRE(reply.message == "unauthorized");
        }
        Envelope const allowed =
            ask(service, *authorizer, request("ui-fetch", "vera", fetchBody(hashOf("screen", "lims.verify"))));
        REQUIRE(allowed.kind == "ok");
    }
    SECTION("a hash nobody serves is answered only past the gate") {
        std::string const unknown = contentHash("nothing");
        REQUIRE(ask(service, *authorizer, request("ui-fetch", "tech", fetchBody(unknown))).message == "not found");
        REQUIRE(ask(service, *authorizer, request("ui-fetch", "", fetchBody(unknown))).message == "unauthorized");
    }
    SECTION("a request it cannot read") {
        REQUIRE(ask(service, *authorizer, request("ui-fetch", "tech", R"({"hash":"../../etc/passwd"})")).message ==
                "the ui-fetch request's hash is not a content hash");
        REQUIRE(
            ask(service, *authorizer, request("ui-fetch", "tech", "")).message.starts_with("the ui-fetch request: "));
    }
}

TEST_CASE("ui-fetch serves equal bytes under any entry that admits the caller", "[ui-service][fetch]") {
    // A screen with no query and a delivered component with the same bytes share one file.
    std::string const doc = R"({"vocab":"ui/1","id":"same","view":{"kind":"text","text":"x"}})";
    UiRegistry registry = emptyRegistry();
    CatalogEntry unavailable = entry("same");
    unavailable.available = false;
    REQUIRE(registry.addScreen(unavailable, doc));
    REQUIRE(registry.addFile(uiservice::file(morph::ui::kComponentFile, "copy", doc)));
    auto const built = registry.build();
    REQUIRE(built);
    UiService service{*built};
    auto const authorizer = uiservice::authorizer();
    REQUIRE((*built)->files.at(contentHash(doc)).holders.size() == 2U);
    Envelope const reply = ask(service, *authorizer, request("ui-fetch", "tech", fetchBody(contentHash(doc))));
    REQUIRE(reply.kind == "ok");
    REQUIRE(reply.body == doc);
}

TEST_CASE("ui-fetch refuses an unavailable screen's document", "[ui-service][fetch]") {
    std::string const doc = R"({"vocab":"ui/1","id":"later","view":{"kind":"text","text":"x"}})";
    UiRegistry registry = emptyRegistry();
    CatalogEntry unavailable = entry("later");
    unavailable.available = false;
    REQUIRE(registry.addScreen(unavailable, doc));
    auto const built = registry.build();
    REQUIRE(built);
    UiService service{*built};
    auto const authorizer = uiservice::authorizer();
    Envelope const reply = ask(service, *authorizer, request("ui-fetch", "vera", fetchBody(contentHash(doc))));
    REQUIRE(reply.message == "unauthorized");
}

TEST_CASE("ui-catalog gives the facts of a public screen it lists disabled", "[ui-service][catalog]") {
    std::string const doc = R"({"vocab":"ui/1","id":"pub","models":{"sample":{"type":"Lims_Sample"}},)"
                            R"("queries":{"report":{"model":"sample","action":"Lims_Report"}},)"
                            R"("view":{"kind":"text","text":"x"}})";
    UiRegistry registry{morph::ui::ApplicationInfo{.id = "pub", .version = "1"}, uiservice::facts()};
    REQUIRE(registry.addScreen(entry("pub", "disable", true), doc));
    auto const built = registry.build();
    REQUIRE(built);
    UiService service{*built};
    auto const authorizer = uiservice::authorizer();
    auto const catalog = morph::ui::parseCatalogReply(ask(service, *authorizer, request("ui-catalog", "tech")).body);
    REQUIRE(catalog);
    REQUIRE(catalog->entries.size() == 1U);
    REQUIRE_FALSE(catalog->entries.front().available);
    REQUIRE(catalog->entries.front().reason == "denied");
    REQUIRE(catalog->actions->contains("Lims_Report"));
    REQUIRE(catalog->permitted.empty());
}

namespace {

/// An authoriser for an application that signs its users in: before sign-in it admits the UI service's reads and
/// nothing else, as a token-checking authoriser that serves a login screen does.
struct SignInFirst final : morph::session::IAuthorizer {
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): IAuthorizer's signature.
    [[nodiscard]] bool authorize(morph::session::Context const& ctx, std::string_view modelType,
                                 std::string_view actionType) const override {
        return !ctx.principal.empty() || morph::ui::isUiServiceRead(modelType, actionType);
    }
};

}  // namespace

// Mutation: admit `ui-evaluate`'s action too, or nothing at all (the login screen is no longer reachable).
TEST_CASE("isUiServiceRead admits the login screen before sign-in, and no other screen", "[ui-service][catalog]") {
    REQUIRE(morph::ui::isUiServiceRead("ui", "hello"));
    REQUIRE(morph::ui::isUiServiceRead("ui", "catalog"));
    REQUIRE(morph::ui::isUiServiceRead("ui", "fetch"));
    REQUIRE_FALSE(morph::ui::isUiServiceRead("ui", "evaluate"));
    REQUIRE_FALSE(morph::ui::isUiServiceRead("Lims_Sample", "fetch"));

    auto const bundle = uiservice::bundle();
    auto const manifest = morph::ui::parseManifest(bundle->manifest);
    REQUIRE(manifest);
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a manifest is keyed by kind, then id.
    auto const hashOf = [&](std::string_view kind, std::string_view id) { return manifest->find(kind, id)->hash; };
    UiService service{bundle};
    SignInFirst const authorizer;
    REQUIRE(ask(service, authorizer, request("ui-hello", "", helloBody({"ui/1", "expr/1", "ui-theme/1"}))).kind ==
            "ok");
    Envelope const catalogReply = ask(service, authorizer, request("ui-catalog", ""));
    REQUIRE(catalogReply.kind == "ok");
    auto const catalog = morph::ui::parseCatalogReply(catalogReply.body);
    REQUIRE(catalog);
    std::vector<std::string> const listedIds = ids(*catalog);
    CHECK(std::ranges::find(listedIds, "auth.login") != listedIds.end());
    CHECK(std::ranges::find(listedIds, "lims.results") == listedIds.end());
    CHECK(ask(service, authorizer, request("ui-fetch", "", fetchBody(hashOf("screen", "auth.login")))).kind == "ok");
    Envelope const results =
        ask(service, authorizer, request("ui-fetch", "", fetchBody(hashOf("screen", "lims.results"))));
    CHECK(results.message == "unauthorized");
}

TEST_CASE("UiRegistry: a theme token nothing reads is logged once at build and does not refuse it",
          "[ui][ui-service][theme]") {
    UiRegistry registry = emptyRegistry();
    auto const theme = [](std::string id, std::string bytes) {
        return morph::ui::BundleFile{
            .kind = "theme", .id = std::move(id), .bytes = std::move(bytes), .isPublic = true};
    };
    REQUIRE(registry.addFile(theme("theme", R"({"vocab": "ui-theme/1", "base": "theme/base.tokens.json"})")));
    REQUIRE(registry.addFile(
        theme("theme/base.tokens.json",
              R"({"color": {"$type": "color", "accent": {"$value": "#17784A"}, "sucess": {"$value": "#00ff00"}}})")));
    std::vector<std::string> lines;
    morph::log::ScopedLoggerOverride const logs{
        [&lines](morph::log::LogLevel, std::string_view message) { lines.emplace_back(message); },
        morph::log::LogLevel::warn};
    REQUIRE(registry.build());
    auto const warnings = std::ranges::count_if(lines, [](std::string const& line) {
        return line.contains("theme theme: theme/base.tokens.json: the token `color.sucess`");
    });
    CHECK(warnings == 1);
    CHECK(lines.size() == 1);
}

TEST_CASE("permittedActions answers ui-catalog's permitted, and screenAdmitted its admission",
          "[ui-service][catalog]") {
    auto const bundle = uiservice::bundle();
    auto const authorizer = uiservice::authorizer();
    morph::session::Context tech;
    tech.principal = "tech";

    std::vector<std::string> const permitted = morph::ui::permittedActions(*bundle, tech, *authorizer);
    CHECK(std::ranges::find(permitted, std::string{"Lims_List"}) != permitted.end());
    CHECK(std::ranges::find(permitted, std::string{"Lims_Pending"}) == permitted.end());
    CHECK(std::ranges::find(permitted, std::string{"Lims_Verify"}) == permitted.end());

    auto const screen = [&bundle](std::string_view id) -> morph::ui::ServedScreen const& {
        auto const found = std::ranges::find(bundle->screens, id, [](auto const& s) { return s.entry.id; });
        REQUIRE(found != bundle->screens.end());
        return *found;
    };
    CHECK(morph::ui::screenAdmitted(screen("lims.results"), tech, *authorizer));
    CHECK_FALSE(morph::ui::screenAdmitted(screen("lims.verify"), tech, *authorizer));
    CHECK_FALSE(morph::ui::screenAdmitted(screen("lims.billing"), tech, *authorizer));
}

TEST_CASE("UiRegistry refuses an application screen id in the custom screens' namespace", "[ui-service][registry]") {
    UiRegistry registry{morph::ui::ApplicationInfo{.id = "lims", .version = "1.0.0"}, uiservice::facts()};
    std::string text{uiservice::kResults};
    text.replace(text.find("lims.results"), std::string_view{"lims.results"}.size(), "custom:results");
    auto const screen = registry.addScreen(entry("custom:results"), text);
    REQUIRE_FALSE(screen);
    CHECK(screen.error().reason.contains("`custom:`"));

    CatalogEntry host = entry("custom:scanner");
    host.host = "Scanner";
    auto const listed = registry.addEntry(host);
    REQUIRE_FALSE(listed);
    CHECK(listed.error().reason.contains("`custom:`"));
}

TEST_CASE("ServedBundle keeps the catalog its documents were loaded with", "[ui-service][registry]") {
    auto const bundle = uiservice::bundle();
    REQUIRE(bundle->catalog.action);
    auto const info = bundle->catalog.action("Lims_List");
    REQUIRE(info);
    CHECK(info->modelType == "Lims_Sample");
    REQUIRE(bundle->catalog.model);
    CHECK(bundle->catalog.model("Lims_Sample").has_value());
}

// Mutation: record a model table as its model with the node's (absent) action (the bundle names an empty action and
// lacks Table.<id>, so the screen does not load with the served facts).
TEST_CASE("ui service: a model table's two actions are served, and the screen loads with the served facts",
          "[ui][service]") {
    morph::ui::Catalog catalog = uiservice::facts();
    catalog.action = [inner = catalog.action](std::string_view id) -> std::optional<morph::ui::ActionInfo> {
        if (id == "Table.samples" || id == "Table.samples.describe") {
            morph::ui::ActionInfo info;
            info.modelType = "Lims_Sample";
            return info;
        }
        return inner(id);
    };
    UiRegistry registry = uiservice::registry(catalog);
    std::string const screen = R"({"vocab":"ui/1","id":"lims.grid","models":{"sample":{"type":"Lims_Sample"}},)"
                               R"("view":{"kind":"table","id":"grid","model":"sample","table":"samples"}})";
    REQUIRE(refused(registry.addScreen(entry("lims.grid"), screen)) == "<accepted>");
    auto const built = registry.build();
    REQUIRE(built);
    auto const served = std::ranges::find((*built)->screens, std::string{"lims.grid"},
                                          [](morph::ui::ServedScreen const& one) { return one.entry.id; });
    REQUIRE(served != (*built)->screens.end());
    std::string named;
    for (auto const& ref : served->actions) {
        named += "{" + ref.modelType + "," + ref.action + "}";
    }
    CHECK(named == "{Lims_Sample,Table.samples}{Lims_Sample,Table.samples.describe}");
    REQUIRE((*built)->actions.has_value());
    CHECK((*built)->actions->contains("Table.samples"));
    CHECK((*built)->actions->contains("Table.samples.describe"));
    CHECK_FALSE((*built)->actions->contains(""));
    morph::ui::CatalogReply reply;
    reply.models = (*built)->models;
    reply.actions = (*built)->actions;
    auto const onClient = morph::ui::loadDocumentText(screen, morph::ui::LoadOptions{.catalog = reply.facts()});
    CHECK((onClient.has_value() ? std::string{"<loaded>"} : onClient.error().reason) == "<loaded>");
}
