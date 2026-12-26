// SPDX-License-Identifier: Apache-2.0
//
// Updates of random copies of random bases: elements, dialogs, forms with and without ids, and overlays, placed
// differently in the copy, with random choices over what changed. An update that applies loads, knows the base's
// version, holds what was taken over, lacks what was dropped, and keeps everything else the copy had.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <cstddef>
#include <cstdint>
#include <morph/ui/custom_screen_versions.hpp>
#include <morph/ui/document.hpp>
#include <morph/ui/value.hpp>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using morph::ui::AddedChoice;
using morph::ui::Json;
using morph::ui::LayoutItemKind;
using morph::ui::RemovedChoice;

std::optional<std::string> schemas(std::string_view action) {
    if (action == "Save") {
        return R"({"properties":{"kept":{"type":"number"},"since2":{"x-since":"2.0"},"since3":{"x-since":"3.0"},)"
               R"("with/slash":{"x-since":"2.0"},"plain":true}})";
    }
    if (action == "Send") {
        return R"({"type":"object"})";
    }
    return std::nullopt;
}

class Documents {
public:
    explicit Documents(std::uint32_t seed) : _random{seed} {}

    // Not a std distribution, whose numbers differ between standard libraries.
    std::size_t below(std::size_t end) { return _random() % end; }

    // A document of elements drawn from one set of ids, so a base and a copy share some of them.
    std::string next(bool copy) {
        _copy = copy;
        _free.clear();
        for (int id = 0; id < 24; ++id) {
            _free.push_back(id);
        }
        for (std::size_t left = _free.size(); left > 1; --left) {
            std::swap(_free.at(left - 1), _free.at(below(left)));
        }
        std::string out = R"({"vocab":"ui/1","id":"doc","models":{"m":{"type":"M"}})";
        if (copy && below(4) != 0) {
            out += R"(,"knownVersion":")" + version() + "\"";
        }
        if (below(3) == 0) {
            out += R"(,"actions":[)" + action() + (below(2) == 0 ? "," + action() : "") + "]";
        }
        std::string children = node(1);
        // Past ten children, the later ones have longer indices than the first.
        for (std::size_t left = below(4) == 0 ? 12 : below(4); left > 0; --left) {
            children += "," + node(1);
        }
        return out + R"(,"view":{"kind":"column","id":"main","children":[)" + children + "]}}";
    }

private:
    std::string version() { return std::array{"1.0", "2.0", "3.0"}.at(below(3)); }

    std::string since() { return below(3) == 0 ? "" : R"(,"since":")" + version() + "\""; }

    std::string idOf(std::string_view prefix) {
        if (_free.empty()) {
            return {};
        }
        std::string const id = std::string{prefix} + std::to_string(_free.back());
        _free.pop_back();
        return R"("id":")" + id + "\"" + since();
    }

    std::string action() {
        std::string const id = idOf("act");
        return "{" + id + (id.empty() ? "" : ",") + R"("label":"Do"})";
    }

    // NOLINTNEXTLINE(misc-no-recursion): a document nests; the depth bounds it.
    std::string node(int depth) {
        std::size_t const kind = below(depth > 3 ? 2 : 5);
        if (kind == 1) {
            return form();
        }
        std::string const id = idOf("e");
        std::string const head = id.empty() ? "{" : "{" + id + ",";
        if (kind == 0 || id.empty()) {
            return head + R"("kind":"text","text":"x"})";
        }
        std::string const out = head + (kind == 4 ? R"("kind":"dialog")" : R"("kind":"column")");
        switch (below(5)) {
            case 0:
                return out + "}";
            case 1:
                return out + R"(,"children":)" + node(depth + 1) + "}";
            case 2:
                return out + R"(,"children":[]})";
            default:
                return out + R"(,"children":[)" + node(depth + 1) + "," + node(depth + 1) + "]}";
        }
    }

    std::string form() {
        std::string out = "{";
        if (below(3) != 0) {
            std::string const id = idOf("form");
            out += id.empty() ? "" : id + ",";
        }
        out += R"("kind":"form","model":"m","action":")";
        out += std::array{"Save", "Save", "Send", "Unknown"}.at(below(4));
        out += "\"";
        if (below(2) == 0) {
            std::string fields;
            for (std::string_view const field : {"kept", "since2", "with/slash", "gone", "gone~too"}) {
                // A base names no field that is gone: it would not load.
                if (below(3) == 0 && (_copy || !field.starts_with("gone"))) {
                    fields += (fields.empty() ? "" : ",") + ("\"" + std::string{field} + "\"") + R"(:{"hidden":true})";
                }
            }
            out += R"(,"fields":{)" + fields + "}";
        }
        return out + "}";
    }

    std::mt19937 _random;
    std::vector<int> _free;
    bool _copy = false;
};

// Every `id` in a document's JSON, with how often it stands there.
// NOLINTNEXTLINE(misc-no-recursion): JSON nests; the generator bounds it.
void idsOf(Json const& json, std::multiset<std::string>& into) {
    if (json.is_object()) {
        for (auto const& [key, value] : json.get_object()) {
            if (key == "id") {
                into.insert(value.get_string());
            }
            idsOf(value, into);
        }
    } else if (json.is_array()) {
        for (Json const& item : json.get_array()) {
            idsOf(item, into);
        }
    }
}

std::multiset<std::string> idsOf(std::string const& text) {
    std::multiset<std::string> out;
    idsOf(morph::ui::parseJson(text).value(), out);
    return out;
}

void check(Documents& random, std::string const& base, std::string const& copy) {
    auto const changes = morph::ui::layoutChanges(base, schemas, copy);
    REQUIRE(changes.has_value());
    CHECK(changes->baseVersion == morph::ui::baseVersion(base, schemas).value());

    morph::ui::LayoutChoices choices;
    for (auto const& addition : changes->added) {
        if (random.below(3) != 0) {
            choices.added.emplace(addition.key, random.below(3) == 0 ? AddedChoice::LeaveOut : AddedChoice::TakeOver);
        }
    }
    bool dropped = false;
    for (auto const& removal : changes->removed) {
        if (random.below(3) != 0) {
            choices.removed.emplace(removal.key, random.below(3) == 0 ? RemovedChoice::Keep : RemovedChoice::Drop);
            dropped = dropped || choices.removed.at(removal.key) == RemovedChoice::Drop;
        }
    }
    auto const updated = morph::ui::applyLayoutChoices(base, schemas, copy, choices);
    if (!updated) {
        // The place of something taken over is missing, taken, or went with something dropped.
        CHECK(
            std::ranges::any_of(choices.added, [](auto const& each) { return each.second == AddedChoice::TakeOver; }));
        auto const held = idsOf(copy);
        for (auto const& addition : changes->added) {
            bool const missing = updated.error().message().contains("`" + addition.id + "` sits inside `" +
                                                                    addition.place.parent + "`");
            CHECK((!missing || dropped || !held.contains(addition.place.parent)));
        }
        return;
    }
    std::multiset<std::string> const ids = idsOf(*updated);
    for (auto const& addition : changes->added) {
        auto const choice = choices.added.find(addition.key);
        bool const taken = choice != choices.added.end() && choice->second == AddedChoice::TakeOver;
        if (addition.kind == LayoutItemKind::Element) {
            CHECK(ids.contains(addition.id) == taken);
        }
    }
    for (auto const& removal : changes->removed) {
        auto const choice = choices.removed.find(removal.key);
        if (removal.kind == LayoutItemKind::Element && choice != choices.removed.end() &&
            choice->second == RemovedChoice::Drop) {
            CHECK_FALSE(ids.contains(removal.id));
        }
    }
    if (!dropped) {
        CHECK(std::ranges::includes(ids, idsOf(copy)));
    }

    // The update knows the base: nothing is new, and what is still gone was kept.
    auto const after = morph::ui::layoutChanges(base, schemas, *updated);
    REQUIRE(after.has_value());
    CHECK(after->knownVersion == changes->baseVersion);
    CHECK_FALSE(after->needsUpdate());
    CHECK(after->added.empty());
    for (auto const& removal : after->removed) {
        auto const choice = choices.removed.find(removal.key);
        CHECK((choice == choices.removed.end() || choice->second == RemovedChoice::Keep));
    }
}

}  // namespace

// Mutations: in `removedBefore`, compare indices as text (an update drops a neighbour of what it names);
// in `markHolders`, mark no holder (nothing goes into an element of the copy); in `trimmed`, drop only the first
// place of a removal.
TEST_CASE("custom screen updates: any copy of any base, whatever the person chose", "[ui][custom-screens][versions]") {
    std::uint32_t const seed = GENERATE(range(1U, 21U));
    Documents random{seed};
    for (int round = 0; round < 60; ++round) {
        std::string const base = random.next(false);
        std::string const copy = random.next(true);
        CAPTURE(seed, round, base, copy);
        check(random, base, copy);
    }
}
