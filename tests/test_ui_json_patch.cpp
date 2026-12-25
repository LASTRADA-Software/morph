// SPDX-License-Identifier: Apache-2.0
//
// JSON Patch apply and structural diff (docs/spec/ui/document.md, "JSON Patch and structural diff").

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <compare>
#include <cstddef>
#include <glaze/glaze.hpp>
#include <morph/ui/json_patch.hpp>
#include <morph/ui/value.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

// NOLINTBEGIN(modernize-use-designated-initializers): tables of cases, one per line.

namespace {

using morph::ui::Json;

/// The JSON @p text as a value; fails the test when it is not JSON.
Json json(std::string_view text) {
    auto parsed = morph::ui::parseJson(text);
    REQUIRE(parsed.has_value());
    return *parsed;
}

std::string written(Json const& value) { return glz::write_json(value).value_or("<unwritable>"); }

/// Whether the two values are the same document: objects match member by member whatever their order.
// NOLINTBEGIN(misc-no-recursion): a document is a tree.
bool same(Json const& left, Json const& right) {
    if (left.data.index() != right.data.index()) {
        return false;
    }
    if (auto const* const leftObject = std::get_if<Json::object_t>(&left.data)) {
        auto const& rightObject = std::get<Json::object_t>(right.data);
        return leftObject->size() == rightObject.size() && std::ranges::all_of(*leftObject, [&](auto const& entry) {
                   auto const found = rightObject.find(entry.first);
                   return found != rightObject.end() && same(entry.second, found->second);
               });
    }
    if (auto const* const leftArray = std::get_if<Json::array_t>(&left.data)) {
        auto const& rightArray = std::get<Json::array_t>(right.data);
        return std::ranges::equal(*leftArray, rightArray,
                                  [](Json const& one, Json const& two) { return same(one, two); });
    }
    // A scalar: the alternatives are the same, so each side holds the type @p one has. Compared by ordering, which
    // also keeps a floating-point number out of an equality test.
    return std::visit(
        [&](auto const& one) {
            using Held = std::decay_t<decltype(one)>;
            if constexpr (std::is_same_v<Held, Json::object_t> || std::is_same_v<Held, Json::array_t>) {
                return false;
            } else if constexpr (std::is_null_pointer_v<Held>) {
                return true;
            } else {
                return std::is_eq(one <=> std::get<Held>(right.data));
            }
        },
        left.data);
}
// NOLINTEND(misc-no-recursion)

struct Pair {
    std::string_view before;
    std::string_view after;
};

}  // namespace

// Mutation: report an array's trailing removals first-to-last, or its trailing additions out of order.
TEST_CASE("a_diff_applied_to_its_before_gives_its_after", "[ui][json_patch]") {
    std::vector<Pair> const cases = {
        {.before = R"({"a":1})", .after = R"({"a":1})"},
        {.before = R"({"a":1})", .after = R"({"a":2})"},
        {.before = R"({"a":1})", .after = R"({"b":1})"},
        {.before = R"({"a":{"b":{"c":1,"d":2}}})", .after = R"({"a":{"b":{"c":1,"d":3,"e":[1]}}})"},
        {.before = R"({"a":{"b":1}})", .after = R"({"a":{}})"},
        {.before = R"({"a":[1,2,3]})", .after = R"({"a":[1,2,3,4,5]})"},
        {.before = R"({"a":[1,2,3,4,5]})", .after = R"({"a":[1,2]})"},
        {.before = R"({"a":[1,2,3]})", .after = R"({"a":[]})"},
        {.before = R"({"a":[]})", .after = R"({"a":[{"x":1},{"y":2}]})"},
        {.before = R"([{"k":1},{"k":2},{"k":3}])", .after = R"([{"k":1},{"k":9}])"},
        {.before = R"({"a":[[1,2],[3]]})", .after = R"({"a":[[1],[3,4],[5]]})"},
        {.before = R"({"a":1})", .after = R"({"a":"1"})"},
        {.before = R"({"a":{"b":1}})", .after = R"({"a":[1]})"},
        {.before = R"({"a":[1]})", .after = R"({"a":{"b":1}})"},
        {.before = R"({"a":null})", .after = R"({"a":false})"},
        {.before = R"({"a/b":1,"c~d":2,"~1":3,"~0/":4})", .after = R"({"a/b":5,"c~d":6,"~1":7,"~0/":8})"},
        {.before = R"({"a/b":{"c~d":[1]}})", .after = R"({"a/b":{"c~d":[1,2],"e/f":1}})"},
        {.before = R"({"":1})", .after = R"({"":2})"},
        {.before = R"({"id":"s","view":{"children":[{"kind":"a"},{"kind":"b"}]}})",
         .after = R"({"id":"s","view":{"children":[{"kind":"b"}]}})"},
        {.before = R"({"a":1})", .after = R"([1])"},
        {.before = R"(1)", .after = R"("x")"},
        {.before = R"(null)", .after = R"({"a":[]})"},
        {.before = R"([])", .after = R"([])"},
    };
    for (Pair const& pair : cases) {
        INFO(pair.before << " -> " << pair.after);
        Json const before = json(pair.before);
        Json const after = json(pair.after);
        Json const patch = morph::ui::diffJson(before, after);
        INFO(written(patch));
        auto const applied = morph::ui::applyJsonPatch(before, patch);
        REQUIRE(applied.has_value());
        CHECK(same(*applied, after));
    }
}

// Mutation: read a `~` followed by anything but 0 or 1, or ending a token, as a literal `~` in a member's name.
TEST_CASE("a_pointer_whose_escape_is_not_0_or_1_is_refused", "[ui][json_patch]") {
    Json const document = json(R"({"a~2b":1,"a~":2,"x":{"a~":3}})");
    std::vector<std::string_view> const patches = {
        R"([{"op":"test","path":"/a~2b","value":1}])", R"([{"op":"test","path":"/a~","value":2}])",
        R"([{"op":"test","path":"/x/a~","value":3}])", R"([{"op":"replace","path":"/a~","value":0}])",
        R"([{"op":"remove","path":"/a~2b"}])",         R"([{"op":"add","path":"/a~2c","value":0}])",
        R"([{"op":"add","path":"/x~2/y","value":0}])", R"([{"op":"move","from":"/a~","path":"/a~"}])",
        R"([{"op":"copy","from":"/a~","path":"/b"}])", R"([{"op":"copy","from":"/x","path":"/b~"}])",
    };
    for (std::string_view const patch : patches) {
        INFO(patch);
        auto const applied = morph::ui::applyJsonPatch(document, json(patch), std::size_t{1024});
        REQUIRE_FALSE(applied.has_value());
        CHECK(applied.error().contains("not a valid JSON Pointer"));
    }
    // The same names, escaped as RFC 6901 writes them, are found.
    auto const escaped = morph::ui::applyJsonPatch(
        document, json(R"([{"op":"test","path":"/a~02b","value":1},{"op":"test","path":"/x/a~0","value":3}])"));
    CHECK(escaped.has_value());
}

// Mutation: drop the index check before the operation -> replace, test and copy read `/a/01` as index 1.
TEST_CASE("an_array_index_with_a_leading_zero_is_refused_by_every_operation", "[ui][json_patch]") {
    Json const document = json(R"({"a":[1,2,[3]],"o":{"01":5}})");
    std::vector<std::string_view> const patches = {
        R"([{"op":"replace","path":"/a/01","value":9}])",   R"([{"op":"remove","path":"/a/01"}])",
        R"([{"op":"test","path":"/a/01","value":2}])",      R"([{"op":"add","path":"/a/01","value":9}])",
        R"([{"op":"copy","from":"/a/01","path":"/b"}])",    R"([{"op":"move","from":"/a/00","path":"/b"}])",
        R"([{"op":"replace","path":"/a/02/0","value":9}])",
    };
    for (std::string_view const patch : patches) {
        INFO(patch);
        auto const applied = morph::ui::applyJsonPatch(document, json(patch));
        CHECK_FALSE(applied.has_value());
    }
    // `0` itself is an index, and `01` names an object's member as any other name does.
    CHECK(morph::ui::applyJsonPatch(document, json(R"([{"op":"replace","path":"/a/0","value":9}])")).has_value());
    CHECK(morph::ui::applyJsonPatch(document, json(R"([{"op":"replace","path":"/o/01","value":9}])")).has_value());
}

// Mutation: report something for equal documents.
TEST_CASE("equal_documents_diff_to_an_empty_patch", "[ui][json_patch]") {
    Json const document = json(R"({"a":[1,{"b":null}],"c":"x"})");
    CHECK(written(morph::ui::diffJson(document, document)) == "[]");
}

// Mutation: skip the `~` escape, escape `/` before `~`, or leave either out.
TEST_CASE("a_diff_escapes_the_tokens_of_its_pointers", "[ui][json_patch]") {
    CHECK(written(morph::ui::diffJson(json(R"({"a/b":1})"), json(R"({"a/b":2})"))) ==
          R"([{"op":"replace","path":"/a~1b","value":2}])");
    CHECK(written(morph::ui::diffJson(json(R"({"c~d":1})"), json(R"({"c~d":2})"))) ==
          R"([{"op":"replace","path":"/c~0d","value":2}])");
    // `~1` as a member name is the two characters ~ and 1, so it is written ~01 and never ~1.
    CHECK(written(morph::ui::diffJson(json(R"({"~1":1})"), json(R"({"~1":2})"))) ==
          R"([{"op":"replace","path":"/~01","value":2}])");
    CHECK(written(morph::ui::diffJson(json(R"({})"), json(R"({"x/~":1})"))) ==
          R"([{"op":"add","path":"/x~1~0","value":1}])");
    CHECK(written(morph::ui::diffJson(json(R"({"x/~":1})"), json(R"({})"))) == R"([{"op":"remove","path":"/x~1~0"}])");
}

// Mutation: remove the trailing elements first-to-last, or add them out of order.
TEST_CASE("a_diff_of_arrays_works_element_by_element_with_a_trailing_add_or_remove", "[ui][json_patch]") {
    CHECK(written(morph::ui::diffJson(json("[1,2,3]"), json("[1,9]"))) ==
          R"([{"op":"replace","path":"/1","value":9},{"op":"remove","path":"/2"}])");
    CHECK(written(morph::ui::diffJson(json("[1,2,3,4]"), json("[1]"))) ==
          R"([{"op":"remove","path":"/3"},{"op":"remove","path":"/2"},{"op":"remove","path":"/1"}])");
    CHECK(written(morph::ui::diffJson(json("[1]"), json("[1,2,3]"))) ==
          R"([{"op":"add","path":"/1","value":2},{"op":"add","path":"/2","value":3}])");
}

// Mutation: descend into a member that is an array on one side and an object on the other, or replace a whole parent
// for a change one level down.
TEST_CASE("a_diff_is_as_deep_as_the_change_and_replaces_a_value_of_another_kind", "[ui][json_patch]") {
    CHECK(written(morph::ui::diffJson(json(R"({"a":{"b":{"c":1}}})"), json(R"({"a":{"b":{"c":2}}})"))) ==
          R"([{"op":"replace","path":"/a/b/c","value":2}])");
    CHECK(written(morph::ui::diffJson(json(R"({"a":{"b":1}})"), json(R"({"a":[1]})"))) ==
          R"([{"op":"replace","path":"/a","value":[1]}])");
    CHECK(written(morph::ui::diffJson(json("1"), json("[]"))) == R"([{"op":"replace","path":"","value":[]}])");
}

// Mutation: apply the operations of a refused patch before the refusal, or drop an operation's number or name.
TEST_CASE("applying_a_patch_names_the_operation_that_cannot_apply_and_changes_nothing", "[ui][json_patch]") {
    Json const document = json(R"({"a":1})");
    struct Refusal {
        std::string_view patch;
        std::string_view expected;
    };
    std::vector<Refusal> const refusals = {
        {.patch = R"([{"op":"replace","path":"/a","value":2},{"op":"remove","path":"/missing"}])",
         .expected = "op 1 (remove /missing): the path does not exist in the document"},
        {.patch = R"([{"op":"test","path":"/a","value":2}])",
         .expected = "op 0 (test /a): the value at the path is not the one the test expects"},
        {.patch = R"([{"op":"add","path":"/x/y","value":1}])", .expected = "op 0 (add /x/y)"},
        {.patch = R"([5])", .expected = "op 0 is not a JSON object"},
        {.patch = R"([{"op":"explode","path":""}])", .expected = "op 0: `op` must be one of"},
        {.patch = R"([{"op":"replace"}])", .expected = "op 0: `path` must be a string"},
        {.patch = R"([{"op":"replace","path":"/a"}])", .expected = "op 0: `replace` needs a `value`"},
        {.patch = R"([{"op":"move","path":"/a"}])", .expected = "op 0: `move` needs a `from`"},
        {.patch = R"([{"op":"copy","path":"/a"}])", .expected = "op 0: `copy` needs a `from`"},
        {.patch = R"({"op":"remove","path":"/a"})", .expected = "a patch must be a JSON array"},
        {.patch = R"("[]")", .expected = "a patch must be a JSON array"},
    };
    for (Refusal const& refusal : refusals) {
        INFO(refusal.patch);
        auto const result = morph::ui::applyJsonPatch(document, json(refusal.patch));
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().contains(refusal.expected));
    }
    CHECK(written(document) == R"({"a":1})");
}

// Mutation: refuse a patch that is an empty array, or apply only the first operation.
TEST_CASE("applying_operations_goes_in_order_and_an_empty_patch_changes_nothing", "[ui][json_patch]") {
    Json const document = json(R"({"a":[1,2],"b":{"c":1}})");
    auto const unchanged = morph::ui::applyJsonPatch(document, json("[]"));
    REQUIRE(unchanged.has_value());
    CHECK(same(*unchanged, document));
    auto const patched = morph::ui::applyJsonPatch(
        document, json(R"([{"op":"add","path":"/a/-","value":3},{"op":"copy","from":"/b/c","path":"/d"},)"
                       R"({"op":"move","from":"/b","path":"/e"},{"op":"test","path":"/d","value":1},)"
                       R"({"op":"replace","path":"/a/0","value":0},{"op":"remove","path":"/a/1"}])"));
    REQUIRE(patched.has_value());
    CHECK(same(*patched, json(R"({"a":[0,3],"d":1,"e":{"c":1}})")));
}

namespace {

/// A patch of @p count operations that each copy `/view` into its own `children`, doubling the document every time.
Json doublingPatch(int count) {
    std::string text = "[";
    for (int op = 0; op < count; ++op) {
        text += std::string{op == 0 ? "" : ","} + R"({"op":"copy","from":"/view","path":"/view/children/-"})";
    }
    return json(text + "]");
}

}  // namespace

// Mutation: drop the budget check, or check it only after the operation has run.
TEST_CASE("a_patch_that_doubles_the_document_is_refused_at_the_operation_that_passes_the_budget", "[ui][json_patch]") {
    Json const document = json(R"({"id":"s","view":{"kind":"column","children":[{"kind":"text","text":"x"}]}})");
    auto const small = morph::ui::applyJsonPatch(document, doublingPatch(3), 4096);
    REQUIRE(small.has_value());
    // Twelve doublings build about 300 KB; under a 4 KiB budget the seventh is refused before it runs.
    auto const result = morph::ui::applyJsonPatch(document, doublingPatch(12), 4096);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().starts_with("op 6 (copy /view/children/-): the document would be longer than 4096 bytes"));
}

// Mutation: estimate a member's or an element's separator wrongly, or measure a copy at its target.
TEST_CASE("the_budget_admits_a_result_of_exactly_its_length_and_not_one_byte_more", "[ui][json_patch]") {
    std::vector<std::string_view> const patches = {
        R"([{"op":"add","path":"/b","value":{"c":[1,2,"three"]}}])",
        R"([{"op":"add","path":"/a/1","value":"inserted"},{"op":"add","path":"/a/-","value":null}])",
        R"([{"op":"add","path":"/x~1y","value":"escaped name"}])",
        R"([{"op":"copy","from":"/a","path":"/d"},{"op":"copy","from":"/a","path":"/a/0"}])",
        R"([{"op":"replace","path":"/a","value":[1,2,3,4,5,6,7,8,9]}])",
        R"([{"op":"add","path":"","value":{"whole":"new document, longer than the old"}}])",
        R"([{"op":"move","from":"/a","path":"/a-much-longer-name"}])",
    };
    Json const document = json(R"({"a":[1,2],"n":0})");
    for (std::string_view const text : patches) {
        INFO(text);
        auto const unbounded = morph::ui::applyJsonPatch(document, json(text));
        REQUIRE(unbounded.has_value());
        std::size_t const length = written(*unbounded).size();
        INFO(written(*unbounded));
        CHECK(morph::ui::applyJsonPatch(document, json(text), length).has_value());
        auto const refused = morph::ui::applyJsonPatch(document, json(text), length - 1);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().contains("the document would be longer than " + std::to_string(length - 1)));
    }
}

// Mutation: count what a `replace` or a `remove` takes away as nothing, so room freed earlier in the patch is lost.
TEST_CASE("room_a_patch_frees_is_room_it_may_fill_again", "[ui][json_patch]") {
    Json const document = json(R"({"a":")" + std::string(1000, 'x') + R"(","b":")" + std::string(1000, 'y') + R"("})");
    std::size_t const budget = written(document).size();
    auto const replaced = morph::ui::applyJsonPatch(
        document,
        json(R"([{"op":"replace","path":"/a","value":""},{"op":"add","path":"/c","value":")" + std::string(900, 'z') +
             R"("}])"),
        budget);
    CHECK(replaced.has_value());
    auto const removed = morph::ui::applyJsonPatch(
        document,
        json(R"([{"op":"remove","path":"/b"},{"op":"add","path":"/c","value":")" + std::string(900, 'z') + R"("}])"),
        budget);
    CHECK(removed.has_value());
}

namespace {

/// @p depth arrays, each holding the next, around a 0: depth 0 is the bare number. Built as a value, so it may nest
/// deeper than `parseJson` reads.
Json nestedArrays(std::size_t depth) {
    Json value = json("0");
    for (std::size_t level = 0; level < depth; ++level) {
        Json::array_t holder;
        holder.push_back(std::move(value));
        value = Json(std::move(holder));
    }
    return value;
}

/// How deep @p value nests, each object and array one level; walked without recursion.
std::size_t depthOf(Json const& value) {
    std::size_t deepest = 0;
    std::vector<std::pair<Json const*, std::size_t>> pending{{&value, 0}};
    while (!pending.empty()) {
        auto const [at, enclosing] = pending.back();
        pending.pop_back();
        if (auto const* const array = std::get_if<Json::array_t>(&at->data)) {
            deepest = std::max(deepest, enclosing + 1);
            for (Json const& child : *array) {
                pending.emplace_back(&child, enclosing + 1);
            }
        } else if (auto const* const object = std::get_if<Json::object_t>(&at->data)) {
            deepest = std::max(deepest, enclosing + 1);
            for (auto const& [key, child] : *object) {
                pending.emplace_back(&child, enclosing + 1);
            }
        }
    }
    return deepest;
}

/// A patch of one operation: @p op at @p path, with `value` @p value, or with `from` @p from for a copy or a move.
Json oneOperation(std::string_view op, std::string_view path, Json const* value,
                  std::optional<std::string_view> from = std::nullopt) {
    Json::object_t fields{{"op", Json(std::string{op})}, {"path", Json(std::string{path})}};
    if (value != nullptr) {
        fields.emplace("value", *value);
    }
    if (from) {
        fields.emplace("from", Json(std::string{*from}));
    }
    Json::array_t operations;
    operations.emplace_back(std::move(fields));
    Json patch;
    patch.data = std::move(operations);
    return patch;
}

}  // namespace

// The bound is `kMaxJsonDepth` for the patched document, at every operation that puts a value: a value whose depth
// and path tokens reach 64 is put, one level more is refused before it is applied, for `add`, `replace`, `copy` and
// `move` alike. A copy of a value into its own innermost array, which doubles its depth, is refused at that copy.
// Mutation: drop the depth check -> two doubling copies nest the document 241 deep.
TEST_CASE("a_patch_cannot_nest_the_document_past_kMaxJsonDepth", "[ui][json_patch]") {
    Json const document = json(R"({"d":1,"o":{}})");
    for (std::string_view const op : {"add", "replace"}) {
        INFO(op);
        Json const atBound = nestedArrays(morph::ui::kMaxJsonDepth - 1);
        auto const put = morph::ui::applyJsonPatch(document, oneOperation(op, "/d", &atBound));
        REQUIRE(put.has_value());
        CHECK(depthOf(*put) == morph::ui::kMaxJsonDepth);
        Json const past = nestedArrays(morph::ui::kMaxJsonDepth);
        auto const refused = morph::ui::applyJsonPatch(document, oneOperation(op, "/d", &past));
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error() == "op 0 (" + std::string{op} + " /d): the document would nest deeper than 64 levels");
    }
    Json::object_t holding{{"v", nestedArrays(morph::ui::kMaxJsonDepth - 1)}, {"o", json("{}")}};
    Json const source(std::move(holding));
    for (std::string_view const op : {"copy", "move"}) {
        INFO(op);
        auto const put = morph::ui::applyJsonPatch(source, oneOperation(op, "/w", nullptr, "/v"));
        REQUIRE(put.has_value());
        CHECK(depthOf(*put) == morph::ui::kMaxJsonDepth);
        auto const refused = morph::ui::applyJsonPatch(source, oneOperation(op, "/o/w", nullptr, "/v"));
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error() == "op 0 (" + std::string{op} + " /o/w): the document would nest deeper than 64 levels");
    }
    // The doubling: a 60-deep array, then copies of it into its own innermost array.
    Json::object_t seeded{{"d", nestedArrays(60)}};
    std::string innermost = "/d";
    for (std::size_t level = 0; level < 59; ++level) {
        innermost += "/0";
    }
    Json::array_t copies;
    for (int copy = 0; copy < 2; ++copy) {
        Json::object_t fields{
            {"op", Json(std::string{"copy"})}, {"from", Json(std::string{"/d"})}, {"path", Json(innermost + "/-")}};
        copies.emplace_back(std::move(fields));
    }
    auto const doubled = morph::ui::applyJsonPatch(Json(std::move(seeded)), Json(std::move(copies)), 256 * 1024);
    if (doubled.has_value()) {
        FAIL("the doubled document is " << depthOf(*doubled) << " deep");
    }
    CHECK(doubled.error().starts_with("op 0 (copy /d/0/"));
    CHECK(doubled.error().ends_with("): the document would nest deeper than 64 levels"));
}

// RFC 6902 4.6: a `test` compares numbers by value, whatever kind the reader gave each, both ways and inside arrays
// and objects; an integer and a double are compared exactly, so neighbours past 2^53 and a double past the integer
// range differ. RFC 6902 4.4: a `move` onto its own location changes nothing once it exists.
// Mutation: compare numbers by the kind they were read as -> `test 1 vs 1.0` is refused.
TEST_CASE("test_compares_numbers_by_value_and_a_move_onto_itself_is_a_no_op", "[ui][json_patch]") {
    struct Case {
        std::string_view held;
        std::string_view expected;
        bool equal = false;
    };
    for (Case const& item : std::vector<Case>{
             {.held = "1", .expected = "1.0", .equal = true},
             {.held = "1.0", .expected = "1", .equal = true},
             {.held = "10", .expected = "1e1", .equal = true},
             {.held = "0", .expected = "-0", .equal = true},
             {.held = "-0.0", .expected = "0", .equal = true},
             {.held = "-1", .expected = "-1.0", .equal = true},
             {.held = "[1,{\"a\":2}]", .expected = "[1.0,{\"a\":2.0}]", .equal = true},
             {.held = "1.5", .expected = "1.5", .equal = true},
             {.held = "null", .expected = "null", .equal = true},
             {.held = "1", .expected = "1.5", .equal = false},
             {.held = "1", .expected = "\"1\"", .equal = false},
             {.held = "1", .expected = "true", .equal = false},
             {.held = "[1]", .expected = "[1,1]", .equal = false},
             {.held = "9007199254740993", .expected = "9007199254740992.0", .equal = false},
             {.held = "18446744073709551615", .expected = "18446744073709551616.0", .equal = false},
             {.held = "-9223372036854775808", .expected = "-9223372036854775808.0", .equal = true},
         }) {
        INFO(item.held << " vs " << item.expected);
        Json const document = json(R"({"a":)" + std::string{item.held} + "}");
        Json const expected = json(item.expected);
        auto const tested = morph::ui::applyJsonPatch(document, oneOperation("test", "/a", &expected));
        CHECK(tested.has_value() == item.equal);
        if (!item.equal) {
            CHECK(tested.error() == "op 0 (test /a): the value at the path is not the one the test expects");
        }
    }
    Json const document = json(R"({"a":1,"b":[2]})");
    for (std::string_view const at : {"/a", "/b", "/b/0", ""}) {
        INFO(at);
        auto const moved = morph::ui::applyJsonPatch(document, oneOperation("move", at, nullptr, at));
        REQUIRE(moved.has_value());
        CHECK(same(*moved, document));
    }
    auto const missing = morph::ui::applyJsonPatch(document, oneOperation("move", "/x", nullptr, "/x"));
    REQUIRE_FALSE(missing.has_value());
    CHECK(missing.error() == "op 0 (move /x): the path does not exist in the document");
    CHECK_FALSE(morph::ui::applyJsonPatch(document, oneOperation("move", "/a/b", nullptr, "/a")).has_value());
    auto const sibling = morph::ui::applyJsonPatch(document, oneOperation("move", "/ab", nullptr, "/a"));
    REQUIRE(sibling.has_value());
    CHECK(same(*sibling, json(R"({"ab":1,"b":[2]})")));
}

// Mutations: `equalForTest` comparing sizes only, taking a record for a list, or an unsigned number above 2^63 for its
// negative twin; `sameNumber` converting a double outside the integer's range.
TEST_CASE("test_takes_two_values_for_equal_by_what_they_hold", "[ui][json_patch]") {
    struct Case {
        std::string_view held;
        std::string_view expected;
        bool equal;
    };
    std::vector<Case> const cases = {
        {R"({"a":1,"b":[2]})", R"({"b":[2.0],"a":1.0})", true},
        {R"({"a":1})", R"({"a":1,"b":2})", false},
        {R"({"a":1})", R"({"b":1})", false},
        {R"({"a":1})", R"({"a":2})", false},
        {R"({"a":1})", "[1]", false},
        {"[1]", R"({"a":1})", false},
        {R"({"a":1})", "1", false},
        {"1", R"({"a":1})", false},
        {"[1,2]", "[1,2]", true},
        {"[1,2]", "[2,1]", false},
        {"[1,2]", "[1]", false},
        {"[1]", "1", false},
        {"1", "[1]", false},
        {"null", "null", true},
        {"null", "false", false},
        {"true", "true", true},
        {"true", "false", false},
        {"true", "1", false},
        {R"("a")", R"("a")", true},
        {R"("a")", R"("b")", false},
        {R"("1")", "1", false},
        {"18446744073709551615", "18446744073709551615", true},
        {"18446744073709551615", "-1", false},
        {"-1", "-1.0", true},
        {"-1.0", "-1", true},
        {"1.5", "1", false},
        {"1.5", "1.5", true},
        {"1", "1e300", false},
        {"-1", "-1e300", false},
        {"0", "-1.0", false},
    };
    for (Case const& one : cases) {
        CAPTURE(one.held, one.expected);
        Json const document = json(R"({"v":)" + std::string{one.held} + "}");
        auto const applied = morph::ui::applyJsonPatch(
            document, json(R"([{"op":"test","path":"/v","value":)" + std::string{one.expected} + "}]"));
        CHECK(applied.has_value() == one.equal);
        if (!applied) {
            CHECK(applied.error().contains("the value at the path is not the one the test expects"));
        }
    }
}

// Mutations: `growthOf` counting an operation that cannot apply, so its refusal names the budget and not the path;
// `placeOf` taking a path without a slash for a member.
TEST_CASE("an_operation_that_cannot_apply_is_refused_for_its_path_under_a_budget_too", "[ui][json_patch]") {
    struct Case {
        std::string_view operation;
        std::string_view why;
    };
    std::vector<Case> const cases = {
        {R"({"op":"add","path":"/no/where","value":1})", "op 0 (add /no/where): the path does not exist"},
        {R"({"op":"add","path":"plain","value":1})", "op 0 (add plain): the path is not a valid JSON Pointer"},
        {R"({"op":"remove","path":"/no"})", "op 0 (remove /no): the path does not exist"},
        {R"({"op":"remove","path":"/no/where"})", "op 0 (remove /no/where): the path does not exist"},
        {R"({"op":"replace","path":"/no","value":1})", "op 0 (replace /no): the path does not exist"},
        {R"({"op":"copy","from":"/no","path":"/a"})", "op 0 (copy /a): the path does not exist"},
        {R"({"op":"copy","from":"/no/where","path":"/a"})", "op 0 (copy /a): the path does not exist"},
        {R"({"op":"move","from":"/a","path":"/no/where"})", "op 0 (move /no/where): the path does not exist"},
        {R"({"op":"move","from":"/no","path":"/no"})", "op 0 (move /no): the path does not exist"},
        {R"({"op":"test","path":"/no","value":1})", "op 0 (test /no): the path does not exist"},
        {R"({"op":"test","path":"plain","value":1})", "op 0 (test plain): the path is not a valid JSON Pointer"},
        {R"({"op":"add","path":"/a/9","value":1})", "op 0 (add /a/9): "},
    };
    Json const document = json(R"({"a":[1,2],"b":{"c":"x"}})");
    for (Case const& one : cases) {
        CAPTURE(one.operation);
        auto const applied =
            morph::ui::applyJsonPatch(document, json("[" + std::string{one.operation} + "]"), std::size_t{4096});
        REQUIRE_FALSE(applied.has_value());
        CHECK(applied.error().starts_with(one.why));
    }
}

// NOLINTEND(modernize-use-designated-initializers)
