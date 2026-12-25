// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <glaze/glaze.hpp>
#include <glaze/json/patch.hpp>
#include <limits>
#include <morph/ui/json_patch.hpp>
#include <morph/ui/value.hpp>
#include <morph/util/json_write.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace morph::ui {

namespace {

using Object = Json::object_t;
using Array = Json::array_t;
using Operation = glz::patch_op_t<Json>;

using PatchOpName = std::pair<std::string_view, glz::patch_op_type>;

constexpr std::array<PatchOpName, 6> kPatchOps{{{"add", glz::patch_op_type::add},
                                                {"remove", glz::patch_op_type::remove},
                                                {"replace", glz::patch_op_type::replace},
                                                {"move", glz::patch_op_type::move},
                                                {"copy", glz::patch_op_type::copy},
                                                {"test", glz::patch_op_type::test}}};

// The table lists the operations in the enumeration's order, so an operation's number is its place in it.
static_assert(kPatchOps.at(static_cast<std::size_t>(glz::patch_op_type::add)).second == glz::patch_op_type::add &&
              kPatchOps.at(static_cast<std::size_t>(glz::patch_op_type::remove)).second ==
                  glz::patch_op_type::remove &&
              kPatchOps.at(static_cast<std::size_t>(glz::patch_op_type::replace)).second ==
                  glz::patch_op_type::replace &&
              kPatchOps.at(static_cast<std::size_t>(glz::patch_op_type::move)).second == glz::patch_op_type::move &&
              kPatchOps.at(static_cast<std::size_t>(glz::patch_op_type::copy)).second == glz::patch_op_type::copy &&
              kPatchOps.at(static_cast<std::size_t>(glz::patch_op_type::test)).second == glz::patch_op_type::test);

// The entry of kPatchOps called @p name, or null.
[[nodiscard]] PatchOpName const* patchOpNamed(std::string_view name) {
    for (PatchOpName const& entry : kPatchOps) {
        if (entry.first == name) {
            return &entry;
        }
    }
    return nullptr;
}

[[nodiscard]] std::string_view nameOf(glz::patch_op_type kind) {
    return kPatchOps.at(static_cast<std::size_t>(kind)).first;
}

// The member @p key of @p object, or null. The iterator is written out rather than deduced: it is a pointer in glaze's
// map but not necessarily in other standard libraries' containers, and a deduced `auto const*` would claim it is one.
[[nodiscard]] Json const* memberOf(Object const& object, std::string_view key) {
    Object::const_iterator const found = object.find(key);
    return found == object.end() ? nullptr : &found->second;
}

// The operation @p entry of a patch, or why it is not one; @p where names it in the message.
[[nodiscard]] std::expected<Operation, std::string> operationOf(Json const& entry, std::string const& where) {
    auto const* const fields = std::get_if<Object>(&entry.data);
    if (fields == nullptr) {
        return std::unexpected(where + " is not a JSON object");
    }
    auto const stringField = [&](std::string_view key) -> std::optional<std::string> {
        Json const* const child = memberOf(*fields, key);
        auto const* const text = child == nullptr ? nullptr : std::get_if<std::string>(&child->data);
        return text == nullptr ? std::nullopt : std::optional<std::string>{*text};
    };
    auto const name = stringField("op");
    PatchOpName const* const kind = name ? patchOpNamed(*name) : nullptr;
    if (kind == nullptr) {
        return std::unexpected(where + ": `op` must be one of add, remove, replace, move, copy, test");
    }
    auto path = stringField("path");
    if (!path) {
        return std::unexpected(where + ": `path` must be a string, a JSON Pointer");
    }
    Operation op;
    op.op = kind->second;
    op.path = std::move(*path);
    op.from = stringField("from");
    bool const needsValue = kind->second == glz::patch_op_type::add || kind->second == glz::patch_op_type::replace ||
                            kind->second == glz::patch_op_type::test;
    bool const needsFrom = kind->second == glz::patch_op_type::move || kind->second == glz::patch_op_type::copy;
    if (Json const* const value = memberOf(*fields, "value"); value != nullptr) {
        op.value = *value;
    }
    if (needsValue && !op.value) {
        return std::unexpected(where + ": `" + std::string{kind->first} + "` needs a `value`");
    }
    if (needsFrom && !op.from) {
        return std::unexpected(where + ": `" + std::string{kind->first} + "` needs a `from`, a JSON Pointer");
    }
    return op;
}

[[nodiscard]] std::string_view whyFailed(glz::error_ctx const& error) {
    if (error.ec == glz::error_code::nonexistent_json_ptr) {
        return "the path does not exist in the document";
    }
    if (error.ec == glz::error_code::patch_test_failed) {
        return "the value at the path is not the one the test expects";
    }
    if (error.ec == glz::error_code::invalid_json_pointer) {
        return "the path is not a valid JSON Pointer";
    }
    return "the operation cannot be applied there";
}

// The length of @p value written as compact JSON.
[[nodiscard]] std::int64_t writtenSize(Json const& value) {
    return static_cast<std::int64_t>(::morph::json::write(value).value_or(std::string{}).size());
}

// Whether every token of @p tokens that indexes an array of @p document is written as RFC 6901 writes an index: `0`,
// or digits without a leading zero. glaze reads `01` as an index in some operations and refuses it in others, so the
// rule is checked here, the same for every operation. A token that leaves the document is left to the operation.
[[nodiscard]] bool indexesWritten(Json const& document, std::vector<std::string> const& tokens) {
    Json const* node = &document;
    for (std::string const& token : tokens) {
        if (auto const* const items = std::get_if<Array>(&node->data)) {
            if (token.size() > 1 && token.front() == '0') {
                return false;
            }
            std::size_t index = 0;
            std::string_view const digits{token};
            auto const [end, ec] =
                std::from_chars(std::to_address(digits.begin()), std::to_address(digits.end()), index);
            if (ec != std::errc{} || end != std::to_address(digits.end()) || index >= items->size()) {
                return true;
            }
            node = &items->at(index);
        } else if (auto const* const fields = std::get_if<Object>(&node->data)) {
            Object::const_iterator const found = fields->find(token);
            if (found == fields->end()) {
                return true;
            }
            node = &found->second;
        } else {
            return true;
        }
    }
    return true;
}

// Where a path leads: the container that holds its last token, and the value already there, if any.
struct Place {
    Json const* parent = nullptr;
    std::string key;
    Json const* current = nullptr;
};

// The place @p path names in @p document, or nullopt when its parent does not exist. The path "" is the whole
// document, which has no parent.
[[nodiscard]] std::optional<Place> placeOf(Json const& document, std::string_view path) {
    if (path.empty()) {
        return Place{.parent = nullptr, .key = {}, .current = &document};
    }
    std::size_t const slash = path.rfind('/');
    if (slash == std::string_view::npos) {
        return std::nullopt;
    }
    std::string_view const parentPath = path.substr(0, slash);
    Json const* const parent = parentPath.empty() ? &document : glz::navigate_to(&document, parentPath);
    if (parent == nullptr) {
        return std::nullopt;
    }
    return Place{.parent = parent,
                 .key = pointerUnescape(path.substr(slash + 1)).value_or(std::string{}),
                 .current = glz::navigate_to(&document, path)};
}

// The bytes a member or element takes in its container besides its value: a member's quoted name and colon, and the
// comma that separates it from its neighbour.
[[nodiscard]] std::int64_t separatorSize(Place const& place) {
    if (place.parent != nullptr && std::holds_alternative<Object>(place.parent->data)) {
        return writtenSize(Json(place.key)) + 2;
    }
    return place.parent == nullptr ? 0 : 1;
}

// How many bytes the written document grows by when a value of @p bytes is put at @p place: in place of the value
// already there when the operation replaces it, as `replace`, an `add` to an object or to "" do; otherwise as a new
// member or element. An `add` to an array inserts.
[[nodiscard]] std::int64_t growthOfPutting(Place const& place, std::int64_t bytes, glz::patch_op_type kind) {
    bool const inserts = kind != glz::patch_op_type::replace && place.parent != nullptr &&
                         std::holds_alternative<Array>(place.parent->data);
    if (place.current != nullptr && !inserts) {
        return bytes - writtenSize(*place.current);
    }
    return bytes + separatorSize(place);
}

// How many bytes @p op grows the written @p document by, estimated before it runs; nullopt when a path it names does
// not exist or it lacks the `value` or `from` it needs, which the operation itself then refuses. A `copy` is measured
// at its `from`, so a copy that would pass the budget is refused before it is made.
[[nodiscard]] std::optional<std::int64_t> growthOf(Json const& document, Operation const& op) {
    switch (op.op) {
        case glz::patch_op_type::add:
        case glz::patch_op_type::replace: {
            auto const place = placeOf(document, op.path);
            if (!place || !op.value) {
                return std::nullopt;
            }
            return growthOfPutting(*place, writtenSize(*op.value), op.op);
        }
        case glz::patch_op_type::remove: {
            auto const place = placeOf(document, op.path);
            if (!place || place->current == nullptr) {
                return std::nullopt;
            }
            return -(writtenSize(*place->current) + separatorSize(*place));
        }
        case glz::patch_op_type::move:
        case glz::patch_op_type::copy: {
            if (!op.from) {
                return std::nullopt;
            }
            auto const source = placeOf(document, *op.from);
            auto const target = placeOf(document, op.path);
            if (!source || source->current == nullptr || !target) {
                return std::nullopt;
            }
            std::int64_t const bytes = writtenSize(*source->current);
            std::int64_t const put = growthOfPutting(*target, bytes, glz::patch_op_type::add);
            return op.op == glz::patch_op_type::copy ? put : put - bytes - separatorSize(*source);
        }
        case glz::patch_op_type::test:
        default:
            return 0;
    }
}

// How deep @p value nests, counting each object and array as one level, as `kMaxJsonDepth` does; a scalar is 0. It
// is walked with a stack of its own rather than by recursion, since it is measured to keep recursion bounded.
[[nodiscard]] std::size_t depthOf(Json const& value) {
    std::size_t deepest = 0;
    std::vector<std::pair<Json const*, std::size_t>> pending{{&value, 0}};
    while (!pending.empty()) {
        auto const [node, enclosing] = pending.back();
        pending.pop_back();
        if (auto const* const object = std::get_if<Object>(&node->data)) {
            deepest = std::max(deepest, enclosing + 1);
            for (auto const& [key, child] : *object) {
                static_cast<void>(key);
                pending.emplace_back(&child, enclosing + 1);
            }
        } else if (auto const* const array = std::get_if<Array>(&node->data)) {
            deepest = std::max(deepest, enclosing + 1);
            for (Json const& child : *array) {
                pending.emplace_back(&child, enclosing + 1);
            }
        }
    }
    return deepest;
}

// The value @p op puts into the document: an `add`'s or a `replace`'s `value`, the value a `copy` or a `move` takes
// from `from`; null for an operation that puts none, or whose `from` does not exist, which the operation then refuses.
[[nodiscard]] Json const* putValue(Json const& document, Operation const& op) {
    switch (op.op) {
        case glz::patch_op_type::add:
        case glz::patch_op_type::replace:
            return op.value ? &*op.value : nullptr;
        case glz::patch_op_type::move:
        case glz::patch_op_type::copy:
            return op.from ? glz::navigate_to(&document, *op.from) : nullptr;
        case glz::patch_op_type::remove:
        case glz::patch_op_type::test:
        default:  // -Wswitch-default; -Wswitch-enum still requires a case for every operation.
            return nullptr;
    }
}

// An integer and a double are the same number when the double is a whole number the integer's type holds, and
// converts to it exactly; compared without converting the integer to a double, which rounds above 2^53.
template <class Integer>
[[nodiscard]] bool sameNumber(Integer whole, double real) {
    if (!std::isfinite(real) || std::is_neq(std::trunc(real) <=> real)) {
        return false;
    }
    // The bounds are powers of two, which a double holds exactly.
    constexpr auto kBelow = static_cast<double>(std::numeric_limits<Integer>::min());
    constexpr double kAbove = 2.0 * static_cast<double>(Integer{1} << (std::numeric_limits<Integer>::digits - 1));
    if (real < kBelow || real >= kAbove) {
        return false;
    }
    return static_cast<Integer>(real) == whole;
}

// NOLINTBEGIN(misc-no-recursion): a document is a tree, held to `kMaxJsonDepth` while the patch applies.

// Whether @p left and @p right are equal as RFC 6902's `test` compares them: numbers by their value, whatever kind
// each was read as (`1`, `1.0` and `1e0` are equal, and so are `0` and `-0`), objects by their members whatever the
// order, arrays element by element, and every other value by kind and value.
[[nodiscard]] bool equalForTest(Json const& left, Json const& right) {
    auto const* const leftObject = std::get_if<Object>(&left.data);
    auto const* const rightObject = std::get_if<Object>(&right.data);
    if (leftObject != nullptr || rightObject != nullptr) {
        return leftObject != nullptr && rightObject != nullptr && leftObject->size() == rightObject->size() &&
               std::ranges::all_of(*leftObject, [&](auto const& entry) {
                   Json const* const other = memberOf(*rightObject, entry.first);
                   return other != nullptr && equalForTest(entry.second, *other);
               });
    }
    auto const* const leftArray = std::get_if<Array>(&left.data);
    auto const* const rightArray = std::get_if<Array>(&right.data);
    if (leftArray != nullptr || rightArray != nullptr) {
        return leftArray != nullptr && rightArray != nullptr &&
               std::ranges::equal(*leftArray, *rightArray,
                                  [](Json const& one, Json const& two) { return equalForTest(one, two); });
    }
    return std::visit(
        [](auto const& one, auto const& two) {
            using One = std::decay_t<decltype(one)>;
            using Two = std::decay_t<decltype(two)>;
            constexpr bool oneWhole =
                std::disjunction_v<std::is_same<One, std::uint64_t>, std::is_same<One, std::int64_t>>;
            constexpr bool twoWhole =
                std::disjunction_v<std::is_same<Two, std::uint64_t>, std::is_same<Two, std::int64_t>>;
            if constexpr (oneWhole && twoWhole) {
                return std::cmp_equal(one, two);
            } else if constexpr (oneWhole && std::is_same_v<Two, double>) {
                return sameNumber(one, two);
            } else if constexpr (std::is_same_v<One, double> && twoWhole) {
                return sameNumber(two, one);
            } else if constexpr (!std::is_same_v<One, Two> || std::is_same_v<One, Object> ||
                                 std::is_same_v<One, Array>) {
                return false;
            } else if constexpr (std::is_null_pointer_v<One>) {
                return true;
            } else {
                // Ordered rather than tested with `==`, which keeps a double out of an equality test.
                return std::is_eq(one <=> two);
            }
        },
        left.data, right.data);
}

// NOLINTEND(misc-no-recursion)

// RFC 6902's `test`: the value at @p path, which must exist, equals @p expected as `equalForTest` compares them.
[[nodiscard]] glz::error_ctx testValue(Json const& document, std::string_view path, Json const& expected) {
    Json const* const target = glz::navigate_to(&document, path);
    if (target == nullptr) {
        return glz::error_ctx{.count = 0,
                              .ec = path.empty() || path.front() == '/' ? glz::error_code::nonexistent_json_ptr
                                                                        : glz::error_code::invalid_json_pointer};
    }
    if (!equalForTest(*target, expected)) {
        return glz::error_ctx{.count = 0, .ec = glz::error_code::patch_test_failed};
    }
    return {};
}

[[nodiscard]] Json operation(std::string_view name, std::string const& path, Json const* value) {
    Object fields{{"op", Json(std::string{name})}, {"path", Json(path)}};
    if (value != nullptr) {
        fields.emplace("value", *value);
    }
    Json made(std::move(fields));
    return made;
}

// NOLINTBEGIN(misc-no-recursion): a document is a tree, and both the comparison and the diff follow it down.

// Whether @p left and @p right are the same value. Members of an object are matched by name, not by position, so two
// objects that differ only in member order are equal; two numbers are equal when they have the same kind and value.
[[nodiscard]] bool sameJson(Json const& left, Json const& right) {
    if (left.data.index() != right.data.index()) {
        return false;
    }
    if (auto const* const leftObject = std::get_if<Object>(&left.data)) {
        auto const& rightObject = std::get<Object>(right.data);
        if (leftObject->size() != rightObject.size()) {
            return false;
        }
        return std::ranges::all_of(*leftObject, [&](auto const& entry) {
            Json const* const other = memberOf(rightObject, entry.first);
            return other != nullptr && sameJson(entry.second, *other);
        });
    }
    if (auto const* const leftArray = std::get_if<Array>(&left.data)) {
        auto const& rightArray = std::get<Array>(right.data);
        return std::ranges::equal(*leftArray, rightArray,
                                  [](Json const& one, Json const& two) { return sameJson(one, two); });
    }
    // A scalar: the alternatives are the same, so each side holds the type @p one has. Compared by ordering, which
    // also keeps a floating-point number out of an equality test.
    return std::visit(
        [&](auto const& one) {
            using Held = std::decay_t<decltype(one)>;
            if constexpr (std::is_same_v<Held, Object> || std::is_same_v<Held, Array>) {
                return false;
            } else if constexpr (std::is_null_pointer_v<Held>) {
                return true;
            } else {
                return std::is_eq(one <=> std::get<Held>(right.data));
            }
        },
        left.data);
}

void diffInto(Array& out, std::string const& path, Json const& before, Json const& after);

void diffObjects(Array& out, std::string const& path, Object const& before, Object const& after) {
    for (auto const& [key, old] : before) {
        std::string const child = pointerAppend(path, key);
        if (Json const* const now = memberOf(after, key); now != nullptr) {
            diffInto(out, child, old, *now);
        } else {
            out.push_back(operation("remove", child, nullptr));
        }
    }
    for (auto const& [key, now] : after) {
        if (memberOf(before, key) == nullptr) {
            out.push_back(operation("add", pointerAppend(path, key), &now));
        }
    }
}

void diffArrays(Array& out, std::string const& path, Array const& before, Array const& after) {
    std::size_t const common = std::min(before.size(), after.size());
    for (std::size_t index = 0; index < common; ++index) {
        diffInto(out, path + "/" + std::to_string(index), before.at(index), after.at(index));
    }
    // Removing from the end keeps every index still to be removed where it was.
    for (std::size_t index = before.size(); index > common; --index) {
        out.push_back(operation("remove", path + "/" + std::to_string(index - 1), nullptr));
    }
    for (std::size_t index = common; index < after.size(); ++index) {
        out.push_back(operation("add", path + "/" + std::to_string(index), &after.at(index)));
    }
}

void diffInto(Array& out, std::string const& path, Json const& before, Json const& after) {
    if (sameJson(before, after)) {
        return;
    }
    auto const* const oldObject = std::get_if<Object>(&before.data);
    auto const* const newObject = std::get_if<Object>(&after.data);
    if (oldObject != nullptr && newObject != nullptr) {
        diffObjects(out, path, *oldObject, *newObject);
        return;
    }
    auto const* const oldArray = std::get_if<Array>(&before.data);
    auto const* const newArray = std::get_if<Array>(&after.data);
    if (oldArray != nullptr && newArray != nullptr) {
        diffArrays(out, path, *oldArray, *newArray);
        return;
    }
    out.push_back(operation("replace", path, &after));
}

// NOLINTEND(misc-no-recursion)

}  // namespace

// A document and a patch are told apart by what they are named; the body is one loop over the operations, each read,
// bounded and applied in order.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters,readability-function-cognitive-complexity)
std::expected<Json, std::string> applyJsonPatch(Json document, Json const& patch,
                                                std::optional<std::size_t> maxBytes) {
    auto const* const entries = std::get_if<Array>(&patch.data);
    if (entries == nullptr) {
        return std::unexpected(std::string{"a patch must be a JSON array of operations"});
    }
    std::vector<Operation> ops;
    ops.reserve(entries->size());
    std::size_t index = 0;
    for (Json const& entry : *entries) {
        auto op = operationOf(entry, "op " + std::to_string(index++));
        if (!op.has_value()) {
            return std::unexpected(op.error());
        }
        ops.push_back(std::move(*op));
    }
    // One operation at a time, so a refusal can name it. Under a budget the written size is kept as a running
    // estimate, measured once and then moved by each operation's own growth: writing the whole document after every
    // operation would cost its size each time.
    std::int64_t size = maxBytes ? writtenSize(document) : 0;
    index = 0;
    for (Operation const& op : ops) {
        // Checked here rather than left to glaze, whose walk keeps a `~` that ends a token as a literal `~`.
        auto const pathTokens = pointerTokens(op.path);
        auto const fromTokens = op.from ? pointerTokens(*op.from) : std::optional<std::vector<std::string>>{};
        bool const badPath = !pathTokens;
        if (badPath || (op.from && !fromTokens)) {
            return std::unexpected("op " + std::to_string(index) + " (" + std::string{nameOf(op.op)} + " " + op.path +
                                   "): " + (badPath ? "the path" : "`from`") + " is not a valid JSON Pointer");
        }
        bool const badIndex = !indexesWritten(document, *pathTokens);
        if (badIndex || (fromTokens && !indexesWritten(document, *fromTokens))) {
            return std::unexpected("op " + std::to_string(index) + " (" + std::string{nameOf(op.op)} + " " + op.path +
                                   "): " + (badIndex ? "the path" : "`from`") +
                                   " writes an array index with a leading zero");
        }
        if (maxBytes) {
            if (auto const growth = growthOf(document, op)) {
                size = std::max<std::int64_t>(0, size + *growth);
                if (std::cmp_greater(size, *maxBytes)) {
                    return std::unexpected("op " + std::to_string(index) + " (" + std::string{nameOf(op.op)} + " " +
                                           op.path + "): the document would be longer than " +
                                           std::to_string(*maxBytes) + " bytes");
                }
            }
        }
        // A value is put below as many containers as its path has tokens, so the document stays within
        // `kMaxJsonDepth`, which every recursive pass over it, glaze's copy included, relies on.
        if (Json const* const put = putValue(document, op); put != nullptr) {
            auto const tokens = static_cast<std::size_t>(std::ranges::count(op.path, '/'));
            if (tokens + depthOf(*put) > kMaxJsonDepth) {
                return std::unexpected("op " + std::to_string(index) + " (" + std::string{nameOf(op.op)} + " " +
                                       op.path + "): the document would nest deeper than " +
                                       std::to_string(kMaxJsonDepth) + " levels");
            }
        }
        glz::error_ctx error{};
        if (op.op == glz::patch_op_type::test && op.value) {
            // glaze compares numbers by the kind they were read as, so `1` and `1.0` would differ.
            error = testValue(document, op.path, *op.value);
        } else if (op.op == glz::patch_op_type::move && op.from && *op.from == op.path) {
            // A move onto its own location changes nothing, once that location exists.
            if (glz::navigate_to(&document, op.path) == nullptr) {
                error = glz::error_ctx{.count = 0, .ec = glz::error_code::nonexistent_json_ptr};
            }
        } else {
            error = glz::patch(document, std::vector<Operation>{op},
                               glz::patch_opts{.create_intermediate = false, .atomic = false});
        }
        if (error) {
            return std::unexpected("op " + std::to_string(index) + " (" + std::string{nameOf(op.op)} + " " + op.path +
                                   "): " + std::string{whyFailed(error)});
        }
        ++index;
    }
    return document;
}

Json diffJson(Json const& before, Json const& after) {
    Array operations;
    diffInto(operations, "", before, after);
    Json made(std::move(operations));
    return made;
}

}  // namespace morph::ui
