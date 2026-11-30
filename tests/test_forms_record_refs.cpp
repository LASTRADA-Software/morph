// SPDX-License-Identifier: Apache-2.0
//
// `x-key` and `x-ref`: a schema names the key of a registered record it describes, and the record a member refers
// to, read from the record registry when the schema is generated.

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <glaze/glaze.hpp>
#include <morph/core/payload_schema.hpp>
#include <morph/core/records.hpp>
#include <morph/forms/forms.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// File-scope with external linkage: glaze's reflection needs it, and the registration macro specialises at global
// scope.
// NOLINTBEGIN(misc-use-internal-linkage)

struct RefAuthorId {
    std::int64_t value{0};
    [[nodiscard]] constexpr bool hasValue() const { return value != 0; }
    [[nodiscard]] constexpr std::int64_t operator*() const { return value; }
    [[nodiscard]] constexpr bool operator==(RefAuthorId const&) const = default;
};
struct RefBookId {
    std::int64_t value{0};
    [[nodiscard]] constexpr bool hasValue() const { return value != 0; }
    [[nodiscard]] constexpr std::int64_t operator*() const { return value; }
    [[nodiscard]] constexpr bool operator==(RefBookId const&) const = default;
};
// Shared by two records: never inferred.
struct RefSharedId {
    std::int64_t value{0};
    [[nodiscard]] constexpr bool hasValue() const { return value != 0; }
    [[nodiscard]] constexpr std::int64_t operator*() const { return value; }
    [[nodiscard]] constexpr bool operator==(RefSharedId const&) const = default;
};

template <>
struct glz::meta<RefAuthorId> {
    static constexpr auto value = &RefAuthorId::value;
};
template <>
struct glz::meta<RefBookId> {
    static constexpr auto value = &RefBookId::value;
};
template <>
struct glz::meta<RefSharedId> {
    static constexpr auto value = &RefSharedId::value;
};

struct RefAuthor {
    RefAuthorId id;
    std::string name;
};
struct RefBook {
    RefBookId id;
    RefAuthorId author;
    std::vector<RefAuthorId> coauthors;
    std::optional<RefAuthorId> editor;
    RefSharedId shared;
    std::int64_t authorNumber{};
};
struct RefCoded {
    std::string code;
    std::string label;
};
struct RefSharedOne {
    RefSharedId id;
};
struct RefSharedTwo {
    RefSharedId id;
};
// Registered twice below, as a record in a header included by two translation units is.
struct RefDupeId {
    std::int64_t value{0};
    [[nodiscard]] constexpr bool hasValue() const { return value != 0; }
    [[nodiscard]] constexpr std::int64_t operator*() const { return value; }
    [[nodiscard]] constexpr bool operator==(RefDupeId const&) const = default;
};
template <>
struct glz::meta<RefDupeId> {
    static constexpr auto value = &RefDupeId::value;
};
struct RefDupe {
    RefDupeId id;
};
struct RefDupeAction {
    RefDupeId target;
};

// Lists of ids. Two members of one list type make glaze move the array to `$defs`, and an optional list is wrapped
// in `anyOf`; the keyword must survive both.
struct RefListsAction {
    std::vector<RefAuthorId> first;
    std::vector<RefAuthorId> second;
    std::optional<std::vector<RefBookId>> maybe;
    std::vector<std::int64_t> rawFirst;
    std::vector<std::int64_t> rawSecond;
    std::optional<std::vector<std::int64_t>> rawMaybe;

    static constexpr std::array<morph::forms::FieldMeta, 3> fieldMetadata{
        morph::forms::FieldMeta{.field = "rawFirst"}.withRef("T_RefAuthor"),
        morph::forms::FieldMeta{.field = "rawSecond"}.withRef("T_RefAuthor"),
        morph::forms::FieldMeta{.field = "rawMaybe"}.withRef("T_RefBook"),
    };
};

// Twins of one shape: the first is declared with references, the second is not.
struct RefTwinWith {
    std::int64_t raw{};
    std::optional<std::string> note;

    static constexpr std::array<morph::forms::FieldMeta, 1> fieldMetadata{
        morph::forms::FieldMeta{.field = "raw"}.withRef("T_RefBook"),
    };
};
struct RefTwinWithout {
    std::int64_t raw{};
    std::optional<std::string> note;
};
struct RefUnregistered {
    RefAuthorId owner;
    std::string title;
};
// The shape of RefAuthor, unregistered.
struct RefTwinAuthor {
    RefAuthorId id;
    std::string name;
};

// Actions carrying members typed with the ids above.
struct RefPlainAction {
    RefAuthorId author;
    std::vector<RefBookId> books;
    std::optional<RefBookId> favourite;
    std::int64_t rawAuthor{};
    std::vector<std::int64_t> rawAuthors;
    RefSharedId shared;
};
struct RefDeclaredAction {
    std::int64_t rawAuthor{};
    std::vector<std::string> rawBooks;
    RefAuthorId author;
    RefAuthorId unlinked;

    static constexpr std::array<morph::forms::FieldMeta, 4> fieldMetadata{
        morph::forms::FieldMeta{.field = "rawAuthor", .ref = "T_RefAuthor"},
        morph::forms::FieldMeta{.field = "rawBooks"}.withRef("T_RefBook"),
        morph::forms::FieldMeta{.field = "author", .ref = "T_RefBook"},
        morph::forms::FieldMeta{.field = "unlinked"}.withRef("-"),
    };
};
struct RefUnknownAction {
    std::int64_t target{};

    static constexpr std::array<morph::forms::FieldMeta, 1> fieldMetadata{
        morph::forms::FieldMeta{.field = "target", .ref = "T_NoSuchRecord"},
    };
};
struct RefHolder {
    RefBook book;
    std::vector<RefAuthor> authors;
};

// NOLINTEND(misc-use-internal-linkage)

BRIDGE_REGISTER_RECORD(RefAuthor, "T_RefAuthor")
BRIDGE_REGISTER_RECORD(RefBook, "T_RefBook")
BRIDGE_REGISTER_RECORD(RefCoded, "T_RefCoded", morph::record::key<&RefCoded::code>)
BRIDGE_REGISTER_RECORD(RefSharedOne, "T_RefSharedOne")
BRIDGE_REGISTER_RECORD(RefSharedTwo, "T_RefSharedTwo")
BRIDGE_REGISTER_RECORD(RefDupe, "T_RefDupe")
BRIDGE_REGISTER_RECORD(RefDupe, "T_RefDupe")

namespace {

glz::generic_u64 parse(std::string const& schema) {
    glz::generic_u64 dom{};
    REQUIRE(!glz::read_json(dom, schema));
    return dom;
}

// The value of `keyword` on the object node, or empty when the node has none.
std::string keywordOf(glz::generic_u64 const& node, std::string_view keyword) {
    auto const* object = node.get_if<glz::generic_u64::object_t>();
    if (object == nullptr) {
        return {};
    }
    auto const* const found = object->find(keyword);
    if (found == object->end()) {
        return {};
    }
    auto const* text = found->second.get_if<std::string>();
    return text != nullptr ? *text : std::string{};
}

glz::generic_u64 const& member(glz::generic_u64 const& node, std::string_view key) {
    auto const* object = node.get_if<glz::generic_u64::object_t>();
    REQUIRE(object != nullptr);
    auto const* const found = object->find(key);
    REQUIRE(found != object->end());
    return found->second;
}

glz::generic_u64 const& property(glz::generic_u64 const& root, std::string_view name) {
    return member(member(root, "properties"), name);
}

}  // namespace

TEST_CASE("a registered record's schema names its key member", "[forms][x-key]") {
    auto const idKeyed = parse(morph::forms::schemaJson<RefAuthor>());
    REQUIRE(keywordOf(idKeyed, "x-key") == "id");

    auto const codeKeyed = parse(morph::forms::schemaJson<RefCoded>());
    REQUIRE(keywordOf(codeKeyed, "x-key") == "code");
}

TEST_CASE("a type that is not a keyed record has no key keyword", "[forms][x-key]") {
    REQUIRE(keywordOf(parse(morph::forms::schemaJson<RefPlainAction>()), "x-key").empty());
    REQUIRE(keywordOf(parse(morph::forms::schemaJson<RefUnregistered>()), "x-key").empty());
}

TEST_CASE("a nested registered record carries its key keyword", "[forms][x-key]") {
    auto const root = parse(morph::forms::schemaJson<RefHolder>());
    REQUIRE(keywordOf(root, "x-key").empty());
    // A single use is inlined, a second would move it to $defs; the node under `book` is the record's schema.
    REQUIRE(keywordOf(property(root, "book"), "x-key") == "id");
    REQUIRE(keywordOf(member(property(root, "authors"), "items"), "x-key") == "id");
}

TEST_CASE("a member typed with another record's strong id names that record", "[forms][x-ref]") {
    auto const root = parse(morph::forms::schemaJson<RefPlainAction>());
    REQUIRE(keywordOf(property(root, "author"), "x-ref") == "T_RefAuthor");
    REQUIRE(keywordOf(property(root, "favourite"), "x-ref") == "T_RefBook");
}

TEST_CASE("a vector of strong ids carries the reference on its property", "[forms][x-ref]") {
    auto const root = parse(morph::forms::schemaJson<RefPlainAction>());
    auto const& books = property(root, "books");
    REQUIRE(keywordOf(books, "x-ref") == "T_RefBook");
}

TEST_CASE("a list keeps its reference where glaze moves it to defs or wraps it in anyOf", "[forms][x-ref]") {
    auto const root = parse(morph::forms::schemaJson<RefListsAction>());
    // The shapes the test is about: two lists of one type are a `$ref`, an optional list an `anyOf`.
    REQUIRE_FALSE(keywordOf(property(root, "first"), "$ref").empty());
    REQUIRE_FALSE(keywordOf(property(root, "second"), "$ref").empty());
    REQUIRE(property(root, "maybe").get_if<glz::generic_u64::object_t>()->contains("anyOf"));
    CHECK(keywordOf(property(root, "first"), "x-ref") == "T_RefAuthor");
    CHECK(keywordOf(property(root, "second"), "x-ref") == "T_RefAuthor");
    CHECK(keywordOf(property(root, "maybe"), "x-ref") == "T_RefBook");
}

TEST_CASE("a declared ref on a list of raw values sits on the property in every shape", "[forms][x-ref]") {
    auto const root = parse(morph::forms::schemaJson<RefListsAction>());
    CHECK(keywordOf(property(root, "rawFirst"), "x-ref") == "T_RefAuthor");
    CHECK(keywordOf(property(root, "rawSecond"), "x-ref") == "T_RefAuthor");
    CHECK(keywordOf(property(root, "rawMaybe"), "x-ref") == "T_RefBook");
    REQUIRE(property(root, "rawMaybe").get_if<glz::generic_u64::object_t>()->contains("anyOf"));
}

TEST_CASE("a raw integer member is never inferred to refer to a record", "[forms][x-ref]") {
    auto const root = parse(morph::forms::schemaJson<RefPlainAction>());
    REQUIRE(keywordOf(property(root, "rawAuthor"), "x-ref").empty());
    REQUIRE(keywordOf(property(root, "rawAuthors"), "x-ref").empty());
}

TEST_CASE("a record registered twice counts once when a member is inferred", "[forms][x-ref]") {
    auto const root = parse(morph::forms::schemaJson<RefDupeAction>());
    CHECK(keywordOf(property(root, "target"), "x-ref") == "T_RefDupe");
}

TEST_CASE("a strong id shared by two records is not inferred", "[forms][x-ref]") {
    auto const root = parse(morph::forms::schemaJson<RefPlainAction>());
    REQUIRE(keywordOf(property(root, "shared"), "x-ref").empty());
}

TEST_CASE("the key member of a record does not refer to its own record", "[forms][x-ref]") {
    auto const root = parse(morph::forms::schemaJson<RefBook>());
    REQUIRE(keywordOf(property(root, "id"), "x-ref").empty());
    REQUIRE(keywordOf(property(root, "author"), "x-ref") == "T_RefAuthor");
    REQUIRE(keywordOf(property(root, "coauthors"), "x-ref") == "T_RefAuthor");
}

TEST_CASE("a declared ref gives a raw member a reference and overrides an inferred one", "[forms][x-ref]") {
    auto const root = parse(morph::forms::schemaJson<RefDeclaredAction>());
    REQUIRE(keywordOf(property(root, "rawAuthor"), "x-ref") == "T_RefAuthor");
    REQUIRE(keywordOf(property(root, "rawBooks"), "x-ref") == "T_RefBook");
    // Inferred "T_RefAuthor", declared "T_RefBook".
    REQUIRE(keywordOf(property(root, "author"), "x-ref") == "T_RefBook");
}

TEST_CASE("a ref of a dash suppresses an inferred reference", "[forms][x-ref]") {
    auto const root = parse(morph::forms::schemaJson<RefDeclaredAction>());
    REQUIRE(keywordOf(property(root, "unlinked"), "x-ref").empty());
}

TEST_CASE("a ref naming no registered record is refused", "[forms][x-ref]") {
    REQUIRE_THROWS_AS(morph::forms::schemaJson<RefUnknownAction>(), morph::forms::UnknownRecordRefError);
}

namespace {

// A schema's `properties` and `required`, the parts a reference could disturb, with `x-ref` and `x-key` removed.
std::string shapeWithoutKeywords(std::string const& schema) {
    glz::generic_u64 dom{};
    REQUIRE(!glz::read_json(dom, schema));
    glz::generic_u64 shape{};
    // NOLINTBEGIN(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access): glaze DOM requires operator[]
    shape["properties"] = dom["properties"];
    shape["required"] = dom["required"];
    // NOLINTEND(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
    auto text = glz::write_json(shape).value_or("");
    for (std::string_view const keyword : {R"(,"x-ref":"T_RefAuthor")", R"(,"x-ref":"T_RefBook")"}) {
        for (auto where = text.find(keyword); where != std::string::npos; where = text.find(keyword)) {
            text.erase(where, keyword.size());
        }
    }
    return text;
}

}  // namespace

TEST_CASE("the reference keywords change neither the shape, nor required, nor the payload fingerprint",
          "[forms][x-key]") {
    auto const& with = morph::forms::schemaJson<RefTwinWith>();
    auto const& without = morph::forms::schemaJson<RefTwinWithout>();
    // The twins differ only in what they declare: the keywords are present on one and absent on the other.
    REQUIRE(with.contains("x-ref"));
    REQUIRE_FALSE(without.contains("x-ref"));
    CHECK(shapeWithoutKeywords(with) == shapeWithoutKeywords(without));
    CHECK(morph::model::payloadFingerprint<RefTwinWith>() == morph::model::payloadFingerprint<RefTwinWithout>());

    // A record and an unregistered twin of it: `x-key` is the only difference.
    auto const keyed = parse(morph::forms::schemaJson<RefAuthor>());
    REQUIRE(keywordOf(keyed, "x-key") == "id");
    CHECK(morph::model::payloadFingerprint<RefAuthor>() == morph::model::payloadFingerprint<RefTwinAuthor>());
    CHECK(shapeWithoutKeywords(morph::forms::schemaJson<RefAuthor>()) ==
          shapeWithoutKeywords(morph::forms::schemaJson<RefTwinAuthor>()));
}

TEST_CASE("a payload with the reference keywords decodes and validates as it does without them", "[forms][x-ref]") {
    RefTwinWith with{};
    RefTwinWithout without{};
    std::string const json = R"({"raw":3,"note":"n"})";
    REQUIRE_FALSE(glz::read_json(with, json));
    REQUIRE_FALSE(glz::read_json(without, json));
    CHECK(with.raw == without.raw);
    CHECK(with.note == without.note);
}
