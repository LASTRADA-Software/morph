// SPDX-License-Identifier: Apache-2.0
// Screens nobody would write, used as nobody would use them: each case of the corpus is a document and the seed of a
// user, a server and a host (`RandomUse`). A document that loads must stand all of it, whatever its commands do to one
// another and whatever the replies hold.

#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <glaze/glaze.hpp>
#include <optional>
#include <string>
#include <variant>

#include "ui_corpus.hpp"
#include "ui_random_user_support.hpp"

using morph::ui::Json;
using morph::ui::testing::member;
using morph::ui::testing::RandomUse;

namespace {

/// What one use of a screen came to.
struct Played {
    std::optional<std::string> drawn;
    bool left = false;

    bool operator==(Played const&) const = default;
};

Played play(std::uint32_t seed, std::string const& text, std::size_t steps) {
    RandomUse use{seed};
    Played out{.drawn = use.play(text, steps)};
    out.left = use.leaves();
    return out;
}

}  // namespace

// Mutation: in `Session::fetch`, keep a read's channel once it is answered (a model outlives every screen).
TEST_CASE("ui random use: any screen stands any use, the same way each time, and leaves nothing behind",
          "[ui][interpreter][table]") {
    Json const corpus = morph::ui::testing::loadCorpus(MORPH_UI_RANDOM_USE_CORPUS);
    for (Json const& entry : std::get<Json::array_t>(member(corpus, "cases").data)) {
        std::string const text = glz::write_json(member(entry, "doc")).value_or("");
        auto const seed = static_cast<std::uint32_t>(std::get<std::uint64_t>(member(entry, "seed").data));
        auto const steps = static_cast<std::size_t>(std::get<std::uint64_t>(member(entry, "steps").data));
        CAPTURE(seed, steps, text);
        Played const played = play(seed, text, steps);
        CHECK(played.drawn.has_value());
        CHECK_FALSE(played.left);
        CHECK(play(seed, text, steps) == played);
    }
}
