// SPDX-License-Identifier: Apache-2.0
//
// Random requests to the custom screens model over a store that holds what no save would accept: names too long for a
// reply, documents that are no screen, attributes past their bound. Every request is answered, a refusal says why in
// words of its own, and what a list or a get sends back is bounded and whole UTF-8.

// clang-format off
#include <morph/ui/value.hpp>
// clang-format on

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <morph/core/completion.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/owner_strand.hpp>
#include <morph/ui/bundle.hpp>
#include <morph/ui/custom_screens.hpp>
#include <morph/util/json_write.hpp>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui_custom_screens_support.hpp"

namespace {

namespace ui = morph::ui;
using screens_test::Server;

constexpr std::string_view kNarrow = R"({"vocab":"ui/1","id":"narrow","params":{},"view":{"kind":"text","text":"n"}})";
constexpr std::string_view kKeyed =
    R"({"vocab":"ui/1","id":"keyed","params":{"id":"int"},"view":{"kind":"text","text":"k"}})";

std::shared_ptr<ui::ServedBundle const> served() {
    ui::UiRegistry made = screens_test::registry();
    REQUIRE(made.addScreen(uiservice::entry("narrow"), std::string{kNarrow}).has_value());
    REQUIRE(made.addScreen(uiservice::entry("keyed"), std::string{kKeyed}).has_value());
    auto built = made.build();
    REQUIRE(built.has_value());
    return *built;
}

// Answers at once with what the test put into it, and refuses each third put and remove.
class OddStore final : public ui::ICustomScreenStore {
public:
    explicit OddStore(morph::exec::IExecutor& base) : _strand{base} {}

    [[nodiscard]] morph::async::Completion<std::vector<ui::CustomScreen>> list(ui::CustomScreenScope scope) override {
        CHECK_FALSE(scope.person.empty());
        return answer(screens);
    }

    [[nodiscard]] morph::async::Completion<std::expected<ui::CustomScreen, ui::CustomScreenRefusal>> get(
        ui::CustomScreenKey key) override {
        CHECK(key.id.starts_with("custom:"));
        std::expected<ui::CustomScreen, ui::CustomScreenRefusal> found =
            std::unexpected(ui::CustomScreenRefusal{.reason = "no such screen here"});
        if (auto const held = std::ranges::find(screens, key.id, &ui::CustomScreen::id); held != screens.end()) {
            found = *held;
        }
        return answer(std::move(found));
    }

    [[nodiscard]] morph::async::Completion<std::expected<void, ui::CustomScreenRefusal>> put(
        ui::CustomScreenKey key, ui::CustomScreen screen) override {
        CHECK(key.id == screen.id);
        CHECK(ui::loadDocumentText(screen.document, ui::LoadOptions{}).has_value());
        CHECK(screen.document.contains(screen.id));
        kept = std::move(screen);
        return changed();
    }

    [[nodiscard]] morph::async::Completion<std::expected<void, ui::CustomScreenRefusal>> remove(
        ui::CustomScreenKey /*key*/) override {
        return changed();
    }

    // NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes): a test double the test steers directly.
    std::vector<ui::CustomScreen> screens;
    std::optional<ui::CustomScreen> kept;
    // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes)

private:
    template <typename T>
    morph::async::Completion<T> answer(T value) {
        auto [completion, promise] = morph::async::Completion<T>::makeSettleable(&_strand);
        _strand.postTask(
            [settle = std::move(promise), held = std::move(value)] mutable { settle.resolve(std::move(held)); });
        return std::move(completion);
    }

    morph::async::Completion<std::expected<void, ui::CustomScreenRefusal>> changed() {
        std::expected<void, ui::CustomScreenRefusal> outcome;
        if (++_changes % 3 == 0) {
            outcome = std::unexpected(ui::CustomScreenRefusal{.reason = "the store is full"});
        }
        return answer(std::move(outcome));
    }

    int _changes = 0;
    morph::exec::OwnerStrand _strand;
};

// Whether @p text is at most a name's length and ends no character part way.
bool bounded(std::string const& text) {
    if (text.size() > ui::kMaxNameBytes) {
        return false;
    }
    std::size_t at = 0;
    while (at < text.size()) {
        auto const lead = static_cast<unsigned char>(text.at(at));
        std::size_t size = 4;
        if (lead < 0x80U) {
            size = 1;
        } else if (lead < 0xE0U) {
            size = 2;
        } else if (lead < 0xF0U) {
            size = 3;
        }
        if ((lead & 0xC0U) == 0x80U || at + size > text.size()) {
            return false;
        }
        at += size;
    }
    return true;
}

std::string repeated(std::string_view piece, std::size_t times) {
    std::string out;
    for (std::size_t left = times; left > 0; --left) {
        out += piece;
    }
    return out;
}

class Requests {
public:
    explicit Requests(std::uint32_t seed) : _random{seed} {
        for (std::size_t at = 0; at < 6; ++at) {
            _store->screens.push_back(
                {.id = "custom:" + std::to_string(at) + (below(5) == 0 ? repeated("i", 300) : ""),
                 .title = below(3) == 0 ? "xy" + repeated("\xE2\x82\xAC", 100) : "Mine",
                 .basedOn = basedOn(),
                 .document = document(),
                 .savedAt = {},
                 .savedBy = below(2) == 0 ? "tech" : "somebody",
                 .attributes = attributes()});
        }
    }

    void next() {
        switch (below(6)) {
            case 0:
                list();
                break;
            case 1:
                get();
                break;
            case 2:
                ask(ui::kCustomScreensCheck,
                    ui::CustomScreensCheck{.app = app(), .basedOn = basedOn(), .document = document()});
                break;
            case 3:
                ask(ui::kCustomScreensRemove, ui::CustomScreensRemove{.app = app(), .id = id()});
                break;
            default:
                save();
                break;
        }
    }

private:
    // Not a std distribution, whose numbers differ between standard libraries.
    std::size_t below(std::size_t end) { return _random() % end; }

    std::string app() { return below(8) == 0 ? std::array{"", "other"}.at(below(2)) : "lims"; }

    std::string id() {
        return below(4) == 0 ? std::array<std::string, 3>{"", "lims.base", repeated("n", 300)}.at(below(3))
                             : _store->screens.at(below(_store->screens.size())).id;
    }

    std::string basedOn() {
        return std::array<std::string, 7>{"lims.base", "narrow", "narrow", "keyed", "nowhere", "", repeated("b", 300)}
            .at(below(7));
    }

    std::string document() {
        return std::array<std::string, 8>{
            screens_test::baseScreen("custom:x"),
            std::string{kNarrow},
            std::string{kNarrow},
            std::string{kKeyed},
            R"({"vocab":"ui/1","id":"custom:x","knownVersion":"1.0","view":{"kind":"text","text":"n"}})",
            "[]",
            "{",
            repeated("[", 200)}
            .at(below(8));
    }

    std::optional<ui::Json::object_t> attributes() {
        if (below(2) == 0) {
            return std::nullopt;
        }
        return ui::Json::object_t{{"note", ui::Json(repeated("a", below(2) == 0 ? 10 : 2000))}};
    }

    template <typename Request>
    morph::wire::Envelope ask(std::string_view action, Request const& request) {
        std::string const person = below(6) == 0 ? "" : "tech";
        auto const body = morph::json::write(request);
        REQUIRE(body.has_value());
        auto const reply = _server.call(action, *body, person);
        CAPTURE(action, *body, reply.message);
        CHECK((reply.kind == "ok" || !reply.message.empty()));
        return reply;
    }

    void check(ui::CustomScreenSummary const& summary) {
        CHECK(bounded(summary.id));
        CHECK(bounded(summary.title));
        CHECK(bounded(summary.basedOn));
        CHECK_FALSE((summary.broken && summary.opensWithoutParams));
        if (summary.opensWithoutParams) {
            CHECK(summary.basedOn != "keyed");
        }
        if (summary.attributes) {
            CHECK(morph::json::write(*summary.attributes).value_or("").size() <= ui::kMaxAttributesBytes);
        }
    }

    void list() {
        auto const reply = ask(ui::kCustomScreensList, ui::CustomScreensList{.app = app()});
        if (reply.kind != "ok") {
            return;
        }
        ui::CustomScreensListed listed;
        REQUIRE_FALSE(glz::read_json(listed, reply.body));
        CHECK(listed.screens.size() <= 4);
        CHECK(listed.truncated == (listed.screens.size() == 4));
        CHECK(std::ranges::is_partitioned(listed.screens, [](auto const& each) { return each.mine; }));
        for (ui::CustomScreenSummary const& summary : listed.screens) {
            check(summary);
        }
    }

    void get() {
        auto const reply = ask(ui::kCustomScreensGet, ui::CustomScreensGet{.app = app(), .id = id()});
        if (reply.kind == "ok") {
            ui::CustomScreenFound found;
            REQUIRE_FALSE(glz::read_json(found, reply.body));
            check(found.summary);
        }
    }

    void save() {
        ui::CustomScreensSave const request{.app = app(),
                                            .id = below(2) == 0 ? std::optional{id()} : std::nullopt,
                                            .title = below(8) == 0 ? "" : "Title",
                                            .basedOn = basedOn(),
                                            .document = document(),
                                            .attributes = attributes()};
        _store->kept.reset();
        auto const reply = ask(ui::kCustomScreensSave, request);
        if (reply.kind != "ok") {
            return;
        }
        REQUIRE(_store->kept.has_value());
        CHECK(_store->kept->savedBy == "tech");
        // A new screen records the version of its base; a saved one keeps what it says.
        if (!request.id) {
            CHECK(_store->kept->document.contains("knownVersion"));
        }
    }

    std::mt19937 _random;
    morph::exec::ThreadPoolExecutor _pool{1};
    std::shared_ptr<OddStore> _store = std::make_shared<OddStore>(_pool);
    Server _server{_store, {.maxDocumentBytes = 4096, .verdictCacheSize = 4, .maxListed = 4}, served()};
};

}  // namespace

// Mutations: in `capped`, cut without stepping back to a character's start; in `summarize`, send the store's
// attributes whatever their length; in `withBaseVersion`, return the text as it is.
TEST_CASE("custom screens: any request over any store is answered within its bounds", "[ui][custom-screens][remote]") {
    std::uint32_t const seed = GENERATE(range(1U, 21U));
    CAPTURE(seed);
    Requests requests{seed};
    for (int round = 0; round < 60; ++round) {
        requests.next();
    }
}
