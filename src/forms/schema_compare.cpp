// SPDX-License-Identifier: Apache-2.0

// The definitions of <morph/forms/schema_compare.hpp>.

#include <algorithm>
#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <glaze/glaze.hpp>
#include <morph/forms/schema_compare.hpp>
#include <morph/ui/value.hpp>
#include <morph/util/json_write.hpp>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace morph::forms {

namespace {

using Dom = glz::generic_u64;
using Object = Dom::object_t;
using Array = Dom::array_t;

// The keywords that never count: presentation, and behaviour that does not change the shape of the data. Prefixes
// are listed with a trailing `*`.
constexpr auto kIgnored = std::to_array<std::string_view>({
    // Presentation.
    "title",
    "description",
    "examples",
    "default",
    "x-order",
    "x-placeholder",
    "x-widget",
    "x-hidden",
    "x-i18n*",
    "x-since",
    "x-key",
    "x-ref",
    "x-layout",
    "x-group",
    "x-column-group",
    "x-section",
    "x-colspan",
    "x-step",
    "x-displayDecimals",
    "x-comparator",
    "x-level",
    "x-blankAs",
    "x-submitMode",
    "x-measure",
    // Declared bounds of a `Ranged` type: they size a slider and are never enforced.
    "x-min",
    "x-max",
    // Behaviour that leaves the shape of the data as it was: what a form shows, where its options come from,
    // which table an action works on, and the digest of a shape this comparison reads directly.
    "x-readonly",
    "x-computed",
    "x-instanceConstraints",
    "x-minimum",
    "x-maximum",
    "x-optionsAction",
    "x-optionValue",
    "x-optionLabel",
    "x-optionsDependsOn",
    "x-table",
    "x-selectionOf",
    "x-rowOf",
    "x-rowEditOf",
    "x-cellEditOf",
    "x-payloadFingerprint",
    "x-payloadShape",
    // Structure: a `$ref`'s target is compared, never its text, and the definitions are reached through the refs.
    "$defs",
    "$schema",
    "$id",
    "$comment",
    "definitions",
    "readOnly",
    "writeOnly",
    "deprecated",
});

// The keywords a comparison step reads (`x-derived` and `x-rules` only for an `Input` schema), so the generic
// comparison of leftovers skips them.
constexpr auto kStepKeys = std::to_array<std::string_view>({
    "type",
    "properties",
    "required",
    "items",
    "format",
    "minimum",
    "maximum",
    "exclusiveMinimum",
    "exclusiveMaximum",
    "minItems",
    "maxItems",
    "minLength",
    "maxLength",
    "multipleOf",
    "additionalProperties",
    "x-exactMinimum",
    "x-exactMaximum",
    "x-decimalPlaces",
    "x-unitAlternatives",
    "ExtUnits",
    "x-derived",
    "x-rules",
});

// Compared, but only as part of a larger form: a null alternative, a closed set of values, a reference.
constexpr auto kFormKeys = std::to_array<std::string_view>({"anyOf", "oneOf", "enum", "const", "$ref"});

bool matches(std::span<std::string_view const> table, std::string_view keyword) {
    return std::ranges::any_of(table, [&](std::string_view entry) {
        return entry.ends_with('*') ? keyword.starts_with(entry.substr(0, entry.size() - 1)) : entry == keyword;
    });
}

Dom const* find(Dom const& node, std::string_view key) {
    auto const* const object = node.get_if<Object>();
    if (object == nullptr) {
        return nullptr;
    }
    auto const* const entry = object->find(key);
    return entry == object->end() ? nullptr : &entry->second;
}

std::string const* text(Dom const* node) { return node == nullptr ? nullptr : node->get_if<std::string>(); }

std::string render(Dom const& node) { return ::morph::json::write(node).value_or("?"); }

// Structural equality, with object members unordered.
// NOLINTBEGIN(misc-no-recursion): a schema is a tree, and comparing it descends it.
bool same(Dom const& lhs, Dom const& rhs) {
    auto const* const left = lhs.get_if<Object>();
    auto const* const right = rhs.get_if<Object>();
    if (left != nullptr && right != nullptr) {
        if (left->size() != right->size()) {
            return false;
        }
        return std::ranges::all_of(*left, [&](auto const& entry) {
            Dom const* const other = find(rhs, entry.first);
            return other != nullptr && same(entry.second, *other);
        });
    }
    auto const* const leftList = lhs.get_if<Array>();
    auto const* const rightList = rhs.get_if<Array>();
    if (leftList != nullptr && rightList != nullptr) {
        return std::ranges::equal(*leftList, *rightList,
                                  [](Dom const& before, Dom const& after) { return same(before, after); });
    }
    if (left != nullptr || right != nullptr || leftList != nullptr || rightList != nullptr) {
        return false;
    }
    return render(lhs) == render(rhs);
}
// NOLINTEND(misc-no-recursion)

// A JSON number, kept exactly while it is an integer.
struct Number {
    bool integral = false;
    bool negative = false;
    std::uint64_t magnitude = 0;
    double real = 0.0;
};

// An integer of the given sign and magnitude.
Number integerNumber(bool negative, std::uint64_t magnitude) {
    Number out;
    out.integral = true;
    out.negative = negative && magnitude != 0;
    out.magnitude = magnitude;
    out.real = negative ? -static_cast<double>(magnitude) : static_cast<double>(magnitude);
    return out;
}

std::optional<Number> numberOf(Dom const* node) {
    if (node == nullptr) {
        return std::nullopt;
    }
    if (auto const* const unsignedValue = node->get_if<std::uint64_t>()) {
        return integerNumber(false, *unsignedValue);
    }
    if (auto const* const signedValue = node->get_if<std::int64_t>()) {
        // The magnitude of the most negative value does not fit the signed type, so it is taken unsigned.
        std::uint64_t const magnitude =
            *signedValue < 0 ? 0 - static_cast<std::uint64_t>(*signedValue) : static_cast<std::uint64_t>(*signedValue);
        return integerNumber(*signedValue < 0, magnitude);
    }
    if (auto const* const real = node->get_if<double>()) {
        Number out;
        out.real = *real;
        return out;
    }
    return std::nullopt;
}

// The decimal integer a string holds, as a number: the exact bound a double could not carry.
std::optional<Number> integerText(Dom const* node) {
    std::string const* const digits = text(node);
    if (digits == nullptr || digits->empty()) {
        return std::nullopt;
    }
    bool const negative = digits->front() == '-';
    std::string_view body{*digits};
    if (negative) {
        body.remove_prefix(1);
    }
    auto const isDigit = [](char symbol) { return symbol >= '0' && symbol <= '9'; };
    if (body.empty() || body.size() > 20 || !std::ranges::all_of(body, isDigit)) {
        return std::nullopt;
    }
    std::uint64_t magnitude = 0;
    for (char const digit : body) {
        auto const next = static_cast<std::uint64_t>(digit - '0');
        if (magnitude > (UINT64_MAX - next) / 10U) {
            return std::nullopt;
        }
        magnitude = (magnitude * 10U) + next;
    }
    return integerNumber(negative, magnitude);
}

std::partial_ordering compare(Number const& lhs, Number const& rhs) {
    if (lhs.integral && rhs.integral) {
        if (lhs.negative != rhs.negative) {
            return lhs.negative ? std::partial_ordering::less : std::partial_ordering::greater;
        }
        // Of two negatives, the larger magnitude is the smaller number.
        return lhs.negative ? rhs.magnitude <=> lhs.magnitude : lhs.magnitude <=> rhs.magnitude;
    }
    return lhs.real <=> rhs.real;
}

// Whether the property of a type is an object schema's own node, rather than a boolean schema.
bool isObject(Dom const& node) { return node.get_if<Object>() != nullptr; }

// The members `overlaid` leaves out of a `$ref` or `anyOf` node: the node's own siblings are all that remain.
constexpr auto kSkipRef = std::to_array<std::string_view>({"$ref", "anyOf"});

// `base`'s members with `overlay`'s on top, except those named in `kSkipRef`.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the node that is kept, then the one laid over it.
Dom overlaid(Dom base, Dom const& overlay) {
    auto const* const members = overlay.get_if<Object>();
    if (members == nullptr) {
        return base;
    }
    // An overlay's `minimum` replaces the whole bound beneath it, the base's exact digits included (likewise
    // `maximum`), as the form engine reads it: a kept companion would be compared in place of the overlay's bound.
    if (auto* const own = base.get_if<Object>(); own != nullptr) {
        for (auto const& [bound, exact] :
             {std::pair{"minimum", "x-exactMinimum"}, std::pair{"maximum", "x-exactMaximum"}}) {
            if (members->contains(std::string{bound}) && !members->contains(std::string{exact})) {
                own->erase(std::string{exact});
            }
        }
    }
    for (auto const& entry : *members) {
        if (std::ranges::find(kSkipRef, entry.first) == kSkipRef.end()) {
            // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access): glaze DOM requires operator[]
            base[entry.first] = entry.second;
        }
    }
    return base;
}

bool isNullSchema(Dom const& node) {
    Dom const* const type = find(node, "type");
    std::string const* const name = text(type);
    auto const* const members = node.get_if<Object>();
    return name != nullptr && *name == "null" && members != nullptr && members->size() == 1;
}

using Refs = std::vector<std::string>;

// A node with its references resolved and its null alternative taken off.
struct Resolved {
    Dom node;
    bool nullable = false;
    // A reference this path had already followed: the node stands for a recursive type, and is not walked again.
    bool cyclic = false;
    // The references followed to reach `node`, from the root.
    Refs followed;
};

Dom const* definition(Dom const& root, std::string_view ref) {
    constexpr std::string_view kPrefix = "#/$defs/";
    if (!ref.starts_with(kPrefix)) {
        return nullptr;
    }
    Dom const* const defs = find(root, "$defs");
    return defs == nullptr ? nullptr : find(*defs, ref.substr(kPrefix.size()));
}

// The node `anyOf` leaves when its null alternative is taken off, with the node's siblings kept; nothing when the node
// is not an `anyOf` of one schema and `{"type": "null"}`.
std::optional<Dom> withoutNullAlternative(Dom const& node) {
    Dom const* const alternatives = find(node, "anyOf");
    auto const* const list = alternatives == nullptr ? nullptr : alternatives->get_if<Array>();
    if (list == nullptr || list->size() != 2) {
        return std::nullopt;
    }
    for (std::size_t other = 0; other < 2; ++other) {
        if (isNullSchema(list->at(1 - other))) {
            return overlaid(list->at(other), node);
        }
    }
    return std::nullopt;
}

// Takes `"null"` out of a `type` that names several, as `std::optional<std::string>` is written.
void takeNullType(Resolved& resolved) {
    Dom const* const type = find(resolved.node, "type");
    auto const* const names = type == nullptr ? nullptr : type->get_if<Array>();
    if (names == nullptr) {
        return;
    }
    Array rest;
    for (Dom const& name : *names) {
        auto const* const value = name.get_if<std::string>();
        if (value != nullptr && *value == "null") {
            resolved.nullable = true;
        } else {
            rest.push_back(name);
        }
    }
    if (rest.size() != names->size()) {
        // Assigned, not brace-initialised: `Dom{rest}` would wrap the list in a one-element list.
        Dom replacement;
        if (rest.size() == 1) {
            replacement = rest.front();
        } else {
            replacement = rest;  // glaze's DOM assigns from a const reference only
        }
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access): glaze DOM requires operator[]
        resolved.node["type"] = std::move(replacement);
    }
}

// The most `$ref` and `anyOf` layers one node is unwrapped through.
constexpr int kMaxUnwrap = 64;

// What `resolve` does at a reference the path is already inside.
enum class Repeat : std::uint8_t {
    // Stop there and mark the node cyclic.
    Stop,
    // Read the definition once more without recording it, so its shape can be compared with the other side's.
    Unroll,
};

// Follows `$ref`s and takes off the null alternative (`anyOf` with `{"type": "null"}`, or `"null"` among the `type`
// names), merging a reference's siblings over its target.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the node, then the document it belongs to.
Resolved resolve(Dom const& start, Dom const& root, Refs followed, Repeat repeat = Repeat::Stop) {
    Resolved out{.node = start, .nullable = false, .cyclic = false, .followed = std::move(followed)};
    for (int step = 0; step < kMaxUnwrap && isObject(out.node); ++step) {
        if (auto inner = withoutNullAlternative(out.node)) {
            out.nullable = true;
            out.node = std::move(*inner);
            continue;
        }
        std::string const* const ref = text(find(out.node, "$ref"));
        Dom const* const target = ref == nullptr ? nullptr : definition(root, *ref);
        if (target == nullptr) {
            break;
        }
        if (std::ranges::find(out.followed, *ref) != out.followed.end()) {
            if (repeat == Repeat::Stop) {
                out.cyclic = true;
                break;
            }
        } else {
            out.followed.push_back(*ref);
        }
        out.node = overlaid(*target, out.node);
    }
    takeNullType(out);
    return out;
}

// `node` with every `$ref` that can be followed replaced by its target, a reference's siblings laid over it, so two
// values compare by what they say rather than by where a definition was written. A reference already being followed
// is a recursive type; it becomes a marker, so the text of a `$ref` never decides a comparison.
// NOLINTBEGIN(misc-no-recursion): a schema is a tree, and expanding it descends it.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the node, then the document it belongs to.
Dom expanded(Dom const& node, Dom const& root, Refs followed) {
    Dom out = node;
    for (int step = 0; step < kMaxUnwrap && isObject(out); ++step) {
        std::string const* const ref = text(find(out, "$ref"));
        if (ref == nullptr) {
            break;
        }
        Dom const* const target = definition(root, *ref);
        if (target == nullptr) {
            break;
        }
        if (std::ranges::find(followed, *ref) != followed.end()) {
            Dom marker{};
            // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access): glaze DOM requires operator[]
            marker["$recursive"] = true;
            return marker;
        }
        followed.push_back(*ref);
        out = overlaid(*target, out);
    }
    if (auto* const members = out.get_if<Object>()) {
        for (auto& entry : *members) {
            entry.second = expanded(entry.second, root, followed);
        }
    } else if (auto* const list = out.get_if<Array>()) {
        for (Dom& entry : *list) {
            entry = expanded(entry, root, followed);
        }
    }
    return out;
}
// NOLINTEND(misc-no-recursion)

// The text of a node without its presentation members, which a reference's siblings (a property's `title`, `x-order`)
// make differ between two uses of one definition.
std::string identity(Dom const& node) {
    auto const* const members = node.get_if<Object>();
    if (members == nullptr) {
        return render(node);
    }
    Dom kept{};
    for (auto const& entry : *members) {
        if (!matches(kIgnored, entry.first)) {
            // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access): glaze DOM requires operator[]
            kept[entry.first] = entry.second;
        }
    }
    return render(kept);
}

// The pointer of the member `name` of the node at `pointer`.
std::string child(std::string const& pointer, std::string_view name) {
    std::string out = pointer;
    out += '/';
    out += name;
    return out;
}

// The word for what happened to a keyword, from whether each side has it.
std::string_view happened(bool before, bool after) {
    if (!before) {
        return "added";
    }
    return after ? "changed" : "removed";
}

// NOLINTBEGIN(misc-no-recursion): a schema is a tree, and comparing it descends it.
class Comparer {
public:
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the earlier schema, then the current one.
    Comparer(Dom const& oldRoot, Dom const& newRoot, SchemaDirection direction)
        : _old{&oldRoot}, _new{&newRoot}, _direction{direction} {}

    std::vector<SchemaChange> run() {
        walk(*_old, *_new, "", {}, {});
        return std::move(_changes);
    }

    // Whether a schema describes an object.
    static bool describesObject(Dom const& root) {
        Resolved const resolved = resolve(root, root, {});
        if (find(resolved.node, "properties") != nullptr) {
            return true;
        }
        std::string const* const type = text(find(resolved.node, "type"));
        return type != nullptr && *type == "object";
    }

private:
    [[nodiscard]] bool breaks(SchemaChangeKind kind, bool bothDirections) const {
        bool const input = _direction == SchemaDirection::Input;
        switch (kind) {
            case SchemaChangeKind::Added:
                return false;
            case SchemaChangeKind::NowRequired:
                return input;
            case SchemaChangeKind::NowOptional:
            case SchemaChangeKind::Removed:
            case SchemaChangeKind::Widened:
                return !input;
            case SchemaChangeKind::Narrowed:
                return bothDirections || input;
            case SchemaChangeKind::Retyped:
            case SchemaChangeKind::Unclassified:
            default:
                return true;
        }
    }

    void report(SchemaChangeKind kind, std::string const& pointer, std::string detail, bool bothDirections = false) {
        _changes.push_back(SchemaChange{
            .kind = kind,
            .pointer = pointer,
            .detail = std::move(detail),
            .breaking = breaks(kind, bothDirections),
        });
    }

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the references followed on the old side, then the new.
    void walk(Dom const& before, Dom const& after, std::string const& pointer, Refs const& oldRefs,
              Refs const& newRefs) {
        Resolved left = resolve(before, *_old, oldRefs);
        Resolved right = resolve(after, *_new, newRefs);
        if (left.cyclic && right.cyclic) {
            return;
        }
        // Only one side is back at a type it is inside: that side is read through its definition once more, so a
        // plain type against a recursive one is compared by shape. Its references stay recorded, so below this point
        // it unrolls again wherever it repeats, while the other side only ever gets deeper until it repeats too.
        bool const unrolled = left.cyclic || right.cyclic;
        if (left.cyclic) {
            left = resolve(before, *_old, oldRefs, Repeat::Unroll);
        }
        if (right.cyclic) {
            right = resolve(after, *_new, newRefs, Repeat::Unroll);
        }
        if (right.nullable && !left.nullable) {
            report(SchemaChangeKind::Widened, pointer, "now accepts null");
        } else if (left.nullable && !right.nullable) {
            report(SchemaChangeKind::Narrowed, pointer, "no longer accepts null");
        }
        // A definition reached by more than one path is compared once, and its changes are reported under the first
        // path that reached it: a chain of definitions that each use the next twice has exponentially many paths and
        // as many pairs as it has definitions. Nodes written inline are not shared, so each path reports its own.
        // An unrolled pair is compared once as well: two sides that repeat at alternating depths would otherwise
        // unroll each other forever.
        bool const shared =
            unrolled || left.followed.size() > oldRefs.size() || right.followed.size() > newRefs.size();
        if (shared && !_compared.emplace(identity(left.node), identity(right.node)).second) {
            return;
        }
        compareNodes(left.node, right.node, pointer, left.followed, right.followed);
    }

    static std::vector<std::string> typeNames(Dom const& node) {
        std::vector<std::string> names;
        Dom const* const type = find(node, "type");
        if (type == nullptr) {
            return names;
        }
        if (auto const* const one = type->get_if<std::string>()) {
            names.push_back(*one);
        } else if (auto const* const list = type->get_if<Array>()) {
            for (Dom const& entry : *list) {
                if (auto const* const name = entry.get_if<std::string>()) {
                    names.push_back(*name);
                }
            }
        }
        std::ranges::sort(names);
        return names;
    }

    static std::string joined(std::vector<std::string> const& names) {
        std::string out;
        for (std::string const& name : names) {
            out += out.empty() ? name : "|" + name;
        }
        return out.empty() ? "none" : out;
    }

    // The values of a closed set: `oneOf` of `const`, `enum`, or a lone `const`; empty for any other node.
    static std::optional<std::vector<Dom>> closedSet(Dom const& node) {
        if (Dom const* const alternatives = find(node, "oneOf")) {
            auto const* const list = alternatives->get_if<Array>();
            if (list == nullptr || list->empty()) {
                return std::nullopt;
            }
            std::vector<Dom> values;
            for (Dom const& alternative : *list) {
                Dom const* const value = find(alternative, "const");
                if (value == nullptr) {
                    return std::nullopt;
                }
                values.push_back(*value);
            }
            return values;
        }
        if (Dom const* const listing = find(node, "enum")) {
            if (auto const* const list = listing->get_if<Array>()) {
                return std::vector<Dom>(list->begin(), list->end());
            }
        }
        if (Dom const* const value = find(node, "const")) {
            return std::vector<Dom>{*value};
        }
        return std::nullopt;
    }

    void compareClosedSets(std::optional<std::vector<Dom>> const& before, std::optional<std::vector<Dom>> const& after,
                           std::string const& pointer) {
        if (!before.has_value() && !after.has_value()) {
            return;
        }
        if (!before.has_value()) {
            report(SchemaChangeKind::Narrowed, pointer, "now a closed set of values");
            return;
        }
        if (!after.has_value()) {
            report(SchemaChangeKind::Widened, pointer, "no longer a closed set of values");
            return;
        }
        for (Dom const& value : *before) {
            if (std::ranges::none_of(*after, [&](Dom const& other) { return same(value, other); })) {
                report(SchemaChangeKind::Narrowed, pointer, "enum value " + render(value) + " removed");
            }
        }
        for (Dom const& value : *after) {
            if (std::ranges::none_of(*before, [&](Dom const& other) { return same(value, other); })) {
                report(SchemaChangeKind::Widened, pointer, "enum value " + render(value) + " added");
            }
        }
    }

    // A bound: raising a lower one, or lowering an upper one, narrows what is accepted.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the keyword, then the keyword carrying its exact text.
    void compareBound(Dom const& before, Dom const& after, std::string_view key, std::string_view exactKey, bool lower,
                      std::string const& pointer) {
        Dom const* const was = find(before, key);
        Dom const* const now = find(after, key);
        if (was == nullptr && now == nullptr) {
            return;
        }
        std::string const name{key};
        if (now == nullptr) {
            report(SchemaChangeKind::Widened, pointer, name + " " + render(*was) + " removed");
            return;
        }
        if (was == nullptr) {
            report(SchemaChangeKind::Narrowed, pointer, name + " " + render(*now) + " added");
            return;
        }
        Dom const* wasExact = exactKey.empty() ? nullptr : find(before, exactKey);
        Dom const* nowExact = exactKey.empty() ? nullptr : find(after, exactKey);
        // The exact text, where a side has it, is what that side's bound is: a bound a double cannot hold has the
        // exact companion, one it can hold has none, and an integer's own JSON text is exact too.
        auto const oldNumber = wasExact != nullptr ? integerText(wasExact) : numberOf(was);
        auto const newNumber = nowExact != nullptr ? integerText(nowExact) : numberOf(now);
        if (!oldNumber.has_value() || !newNumber.has_value()) {
            if (!same(*was, *now)) {
                report(SchemaChangeKind::Unclassified, pointer, "keyword \"" + name + "\" changed");
            }
            return;
        }
        std::partial_ordering const order = compare(*oldNumber, *newNumber);
        if (order == std::partial_ordering::equivalent || order == std::partial_ordering::unordered) {
            return;
        }
        bool const raised = order == std::partial_ordering::less;
        std::string const detail = name + " " + (wasExact != nullptr ? *text(wasExact) : render(*was)) + " -> " +
                                   (nowExact != nullptr ? *text(nowExact) : render(*now));
        report(raised == lower ? SchemaChangeKind::Narrowed : SchemaChangeKind::Widened, pointer, detail);
    }

    void compareFormat(Dom const& before, Dom const& after, std::string const& pointer) {
        Dom const* const was = find(before, "format");
        Dom const* const now = find(after, "format");
        if (was == nullptr && now == nullptr) {
            return;
        }
        if (was != nullptr && now != nullptr && same(*was, *now)) {
            return;
        }
        report(SchemaChangeKind::Narrowed, pointer,
               "format " + (was == nullptr ? std::string{"none"} : render(*was)) + " -> " +
                   (now == nullptr ? std::string{"none"} : render(*now)),
               true);
    }

    void compareMultiple(Dom const& before, Dom const& after, std::string const& pointer) {
        Dom const* const was = find(before, "multipleOf");
        Dom const* const now = find(after, "multipleOf");
        if (was == nullptr && now == nullptr) {
            return;
        }
        if (now == nullptr) {
            report(SchemaChangeKind::Widened, pointer, "multipleOf " + render(*was) + " removed");
        } else if (was == nullptr) {
            report(SchemaChangeKind::Narrowed, pointer, "multipleOf " + render(*now) + " added");
        } else if (!same(*was, *now)) {
            report(SchemaChangeKind::Unclassified, pointer,
                   "keyword \"multipleOf\" changed: " + render(*was) + " -> " + render(*now));
        }
    }

    void compareDecimalPlaces(Dom const& before, Dom const& after, std::string const& pointer) {
        Dom const* const was = find(before, "x-decimalPlaces");
        Dom const* const now = find(after, "x-decimalPlaces");
        if (was == nullptr && now == nullptr) {
            return;
        }
        if (now == nullptr) {
            report(SchemaChangeKind::Widened, pointer, "x-decimalPlaces " + render(*was) + " removed");
            return;
        }
        if (was == nullptr) {
            report(SchemaChangeKind::Narrowed, pointer, "x-decimalPlaces " + render(*now) + " added");
            return;
        }
        auto const oldNumber = numberOf(was);
        auto const newNumber = numberOf(now);
        if (!oldNumber.has_value() || !newNumber.has_value()) {
            if (!same(*was, *now)) {
                report(SchemaChangeKind::Unclassified, pointer, "keyword \"x-decimalPlaces\" changed");
            }
            return;
        }
        std::partial_ordering const order = compare(*oldNumber, *newNumber);
        if (order == std::partial_ordering::less) {
            report(SchemaChangeKind::Widened, pointer, "x-decimalPlaces " + render(*was) + " -> " + render(*now));
        } else if (order == std::partial_ordering::greater) {
            report(SchemaChangeKind::Narrowed, pointer, "x-decimalPlaces " + render(*was) + " -> " + render(*now));
        }
    }

    // The unit a value is in: another unit is another dimension of the value, and every reader of it changes.
    void compareUnit(Dom const& before, Dom const& after, std::string const& pointer) {
        Dom const* const was = find(before, "ExtUnits");
        Dom const* const now = find(after, "ExtUnits");
        if (was == nullptr && now == nullptr) {
            return;
        }
        std::string const* const oldUnit = was == nullptr ? nullptr : text(find(*was, "unitAscii"));
        std::string const* const newUnit = now == nullptr ? nullptr : text(find(*now, "unitAscii"));
        if ((oldUnit == nullptr) != (newUnit == nullptr) || (oldUnit != nullptr && *oldUnit != *newUnit)) {
            report(SchemaChangeKind::Retyped, pointer,
                   "unit " + (oldUnit == nullptr ? std::string{"none"} : "\"" + *oldUnit + "\"") + " -> " +
                       (newUnit == nullptr ? std::string{"none"} : "\"" + *newUnit + "\""));
        }
    }

    static std::vector<std::pair<std::string, Dom const*>> alternativesOf(Dom const& node) {
        std::vector<std::pair<std::string, Dom const*>> out;
        Dom const* const listing = find(node, "x-unitAlternatives");
        auto const* const list = listing == nullptr ? nullptr : listing->get_if<Array>();
        if (list != nullptr) {
            for (Dom const& entry : *list) {
                if (auto const* const unitId = text(find(entry, "id"))) {
                    out.emplace_back(*unitId, &entry);
                }
            }
        }
        return out;
    }

    void compareUnitAlternatives(Dom const& before, Dom const& after, std::string const& pointer) {
        auto const was = alternativesOf(before);
        auto const now = alternativesOf(after);
        for (auto const& [unitId, entry] : was) {
            auto const other = std::ranges::find(now, unitId, &std::pair<std::string, Dom const*>::first);
            if (other == now.end()) {
                report(SchemaChangeKind::Narrowed, pointer, "unit alternative \"" + unitId + "\" removed", true);
                continue;
            }
            Dom const* const wasNum = find(*entry, "num");
            Dom const* const wasDen = find(*entry, "den");
            Dom const* const nowNum = find(*other->second, "num");
            Dom const* const nowDen = find(*other->second, "den");
            bool const changed = (wasNum != nullptr && nowNum != nullptr && !same(*wasNum, *nowNum)) ||
                                 (wasDen != nullptr && nowDen != nullptr && !same(*wasDen, *nowDen));
            if (changed) {
                report(SchemaChangeKind::Retyped, pointer, "unit alternative \"" + unitId + "\" converts differently");
            }
        }
        for (auto const& [unitId, entry] : now) {
            static_cast<void>(entry);
            if (std::ranges::find(was, unitId, &std::pair<std::string, Dom const*>::first) == was.end()) {
                report(SchemaChangeKind::Widened, pointer, "unit alternative \"" + unitId + "\" added");
            }
        }
    }

    void compareAdditional(Dom const& before, Dom const& after, std::string const& pointer, Refs const& oldRefs,
                           Refs const& newRefs) {
        Dom const* const was = find(before, "additionalProperties");
        Dom const* const now = find(after, "additionalProperties");
        if (was == nullptr && now == nullptr) {
            return;
        }
        auto const open = [](Dom const* node) -> std::optional<bool> {
            if (node == nullptr) {
                return true;
            }
            if (bool const* const flag = node->get_if<bool>()) {
                return *flag;
            }
            return std::nullopt;
        };
        auto const oldOpen = open(was);
        auto const newOpen = open(now);
        if (was != nullptr && now != nullptr && isObject(*was) && isObject(*now)) {
            // A map's value schemas: walked as `items` are, so a change behind a `$ref` is seen.
            walk(*was, *now, pointer + "/additionalProperties", oldRefs, newRefs);
            return;
        }
        if (!oldOpen.has_value() || !newOpen.has_value()) {
            if (was == nullptr || now == nullptr || !same(*was, *now)) {
                report(SchemaChangeKind::Unclassified, pointer, "keyword \"additionalProperties\" changed");
            }
            return;
        }
        if (*oldOpen != *newOpen) {
            report(*newOpen ? SchemaChangeKind::Widened : SchemaChangeKind::Narrowed, pointer,
                   *newOpen ? "additional properties now allowed" : "additional properties no longer allowed");
        }
    }

    static std::vector<std::string> requiredNames(Dom const& node) {
        std::vector<std::string> names;
        Dom const* const listing = find(node, "required");
        if (auto const* const list = listing == nullptr ? nullptr : listing->get_if<Array>()) {
            for (Dom const& entry : *list) {
                if (auto const* const name = entry.get_if<std::string>()) {
                    names.push_back(*name);
                }
            }
        }
        return names;
    }

    static Object const* membersOf(Dom const& node) {
        Dom const* const properties = find(node, "properties");
        return properties == nullptr ? nullptr : properties->get_if<Object>();
    }

    static Dom const* memberOf(Object const* members, std::string_view name) {
        if (members == nullptr) {
            return nullptr;
        }
        auto const* const entry = members->find(name);
        return entry == members->end() ? nullptr : &entry->second;
    }

    static bool listed(std::vector<std::string> const& names, std::string_view name) {
        return std::ranges::find(names, name) != names.end();
    }

    void reportRequirement(std::string const& where, bool wasRequired, bool nowRequired) {
        if (nowRequired && !wasRequired) {
            report(SchemaChangeKind::NowRequired, where, "property is now required");
        } else if (wasRequired && !nowRequired) {
            report(SchemaChangeKind::NowOptional, where, "property is now optional");
        }
    }

    void compareProperties(Dom const& before, Dom const& after, std::string const& pointer, Refs const& oldRefs,
                           Refs const& newRefs) {
        auto const* const oldMembers = membersOf(before);
        auto const* const newMembers = membersOf(after);
        auto const oldRequired = requiredNames(before);
        auto const newRequired = requiredNames(after);
        if (oldMembers != nullptr) {
            for (auto const& [name, property] : *oldMembers) {
                std::string const where = child(pointer, name);
                Dom const* const other = memberOf(newMembers, name);
                if (other == nullptr) {
                    report(SchemaChangeKind::Removed, where, "property removed");
                    continue;
                }
                reportRequirement(where, listed(oldRequired, name), listed(newRequired, name));
                walk(property, *other, where, oldRefs, newRefs);
            }
        }
        if (newMembers == nullptr) {
            return;
        }
        for (auto const& entry : *newMembers) {
            if (memberOf(oldMembers, entry.first) != nullptr) {
                continue;
            }
            std::string const where = child(pointer, entry.first);
            if (listed(newRequired, entry.first)) {
                report(SchemaChangeKind::NowRequired, where, "required property added");
            } else {
                report(SchemaChangeKind::Added, where, "property added");
            }
        }
    }

    // The title of an alternative, after its reference is followed.
    [[nodiscard]] static std::optional<std::string> titleOf(Dom const& alternative, Dom const& root,
                                                            Refs const& followed) {
        Resolved const resolved = resolve(alternative, root, followed);
        auto const* const title = text(find(resolved.node, "title"));
        return title == nullptr ? std::nullopt : std::optional<std::string>{*title};
    }

    static Array const* alternativesOf(Dom const& node, std::string_view key) {
        Dom const* const listing = find(node, key);
        return listing == nullptr ? nullptr : listing->get_if<Array>();
    }

    // A union (`anyOf`, `oneOf`) that is not "T or null" or a closed set of constants, as `std::variant` is written.
    // Alternatives match by `title` when every one of them has one, else by position, and each matched pair is
    // compared as a schema: a reference is followed, so an alternative written inline and one in `$defs` are the same.
    // An alternative that is gone narrows what is accepted, one that is new widens it.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the earlier node, then the current one.
    void compareAlternatives(Dom const& before, Dom const& after, std::string_view key, std::string const& pointer,
                             Refs const& oldRefs, Refs const& newRefs) {
        Array const* const was = alternativesOf(before, key);
        Array const* const now = alternativesOf(after, key);
        if (was == nullptr && now == nullptr) {
            return;
        }
        if (was == nullptr || now == nullptr) {
            report(SchemaChangeKind::Retyped, pointer, std::string{key} + (was == nullptr ? " added" : " removed"));
            return;
        }
        std::vector<std::optional<std::string>> oldTitles;
        std::vector<std::optional<std::string>> newTitles;
        for (Dom const& alternative : *was) {
            oldTitles.push_back(titleOf(alternative, *_old, oldRefs));
        }
        for (Dom const& alternative : *now) {
            newTitles.push_back(titleOf(alternative, *_new, newRefs));
        }
        auto const titled = [](std::optional<std::string> const& title) { return title.has_value(); };
        bool const byTitle = std::ranges::all_of(oldTitles, titled) && std::ranges::all_of(newTitles, titled);
        std::vector<bool> matched(now->size(), false);
        for (std::size_t index = 0; index < was->size(); ++index) {
            std::size_t other = index;
            if (byTitle) {
                other =
                    static_cast<std::size_t>(std::ranges::find(newTitles, oldTitles.at(index)) - newTitles.begin());
            }
            std::string const name = byTitle ? oldTitles.at(index).value_or("") : std::to_string(index);
            if (other >= now->size()) {
                report(SchemaChangeKind::Narrowed, pointer,
                       std::string{key} + " alternative \"" + name + "\" removed");
                continue;
            }
            matched.at(other) = true;
            walk(was->at(index), now->at(other), child(child(pointer, key), name), oldRefs, newRefs);
        }
        for (std::size_t index = 0; index < now->size(); ++index) {
            if (!matched.at(index)) {
                std::string const name = byTitle ? newTitles.at(index).value_or("") : std::to_string(index);
                report(SchemaChangeKind::Widened, pointer, std::string{key} + " alternative \"" + name + "\" added");
            }
        }
    }

    static bool derivedMember(Dom const& node) {
        Dom const* const flag = find(node, "x-derived");
        auto const* const value = flag == nullptr ? nullptr : flag->get_if<bool>();
        return value != nullptr && *value;
    }

    // The rules of a node, each with its references followed.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the node, then the document it belongs to.
    [[nodiscard]] static std::vector<Dom> rulesOf(Dom const& node, Dom const& root) {
        std::vector<Dom> rules;
        Dom const* const listing = find(node, "x-rules");
        if (auto const* const list = listing == nullptr ? nullptr : listing->get_if<Array>()) {
            for (Dom const& rule : *list) {
                rules.push_back(expanded(rule, root, {}));
            }
        }
        return rules;
    }

    // What the server checks of a payload and the client only shows: a rule, and a member the model sets. Both narrow
    // what a caller may send, so they are compared for an `Input` schema; a reader of an `Output` schema is not
    // affected by what was demanded of the writer.
    void compareServerChecks(Dom const& before, Dom const& after, std::string const& pointer) {
        if (_direction != SchemaDirection::Input) {
            return;
        }
        bool const wasDerived = derivedMember(before);
        bool const nowDerived = derivedMember(after);
        if (nowDerived && !wasDerived) {
            report(SchemaChangeKind::Narrowed, pointer, "member is now derived: the model sets it");
        } else if (wasDerived && !nowDerived) {
            report(SchemaChangeKind::Widened, pointer, "member is no longer derived");
        }
        auto const oldRules = rulesOf(before, *_old);
        auto const newRules = rulesOf(after, *_new);
        auto const absent = [](std::vector<Dom> const& rules, Dom const& rule) {
            return std::ranges::none_of(rules, [&](Dom const& other) { return same(rule, other); });
        };
        for (Dom const& rule : oldRules) {
            if (absent(newRules, rule)) {
                report(SchemaChangeKind::Widened, pointer, "rule removed or relaxed: " + render(rule));
            }
        }
        for (Dom const& rule : newRules) {
            if (absent(oldRules, rule)) {
                report(SchemaChangeKind::Narrowed, pointer, "rule added or strengthened: " + render(rule));
            }
        }
    }

    void compareNodes(Dom const& before, Dom const& after, std::string const& pointer, Refs const& oldRefs,
                      Refs const& newRefs) {
        if (!isObject(before) || !isObject(after)) {
            if (!same(before, after)) {
                report(SchemaChangeKind::Unclassified, pointer,
                       "schema changed: " + render(before) + " -> " + render(after));
            }
            return;
        }
        auto const oldTypes = typeNames(before);
        auto const newTypes = typeNames(after);
        // The type of a union is the list of its alternatives' types: what changed is told by the alternatives.
        bool const unions = alternativesOf(before, "oneOf") != nullptr && alternativesOf(after, "oneOf") != nullptr &&
                            !closedSet(before).has_value() && !closedSet(after).has_value();
        if (oldTypes != newTypes && !unions) {
            report(SchemaChangeKind::Retyped, pointer, "type " + joined(oldTypes) + " -> " + joined(newTypes));
            return;
        }
        auto const oldSet = closedSet(before);
        auto const newSet = closedSet(after);
        compareClosedSets(oldSet, newSet, pointer);
        compareProperties(before, after, pointer, oldRefs, newRefs);
        Dom const* const oldItems = find(before, "items");
        Dom const* const newItems = find(after, "items");
        if (oldItems != nullptr && newItems != nullptr) {
            walk(*oldItems, *newItems, pointer + "/items", oldRefs, newRefs);
        } else if (oldItems != nullptr || newItems != nullptr) {
            report(SchemaChangeKind::Retyped, pointer, oldItems != nullptr ? "items removed" : "items added");
        }
        compareAlternatives(before, after, "anyOf", pointer, oldRefs, newRefs);
        if (!oldSet.has_value() && !newSet.has_value()) {
            compareAlternatives(before, after, "oneOf", pointer, oldRefs, newRefs);
        }
        compareBound(before, after, "minimum", "x-exactMinimum", true, pointer);
        compareBound(before, after, "maximum", "x-exactMaximum", false, pointer);
        compareBound(before, after, "exclusiveMinimum", "", true, pointer);
        compareBound(before, after, "exclusiveMaximum", "", false, pointer);
        compareBound(before, after, "minItems", "", true, pointer);
        compareBound(before, after, "maxItems", "", false, pointer);
        compareBound(before, after, "minLength", "", true, pointer);
        compareBound(before, after, "maxLength", "", false, pointer);
        compareMultiple(before, after, pointer);
        compareFormat(before, after, pointer);
        compareDecimalPlaces(before, after, pointer);
        compareUnit(before, after, pointer);
        compareUnitAlternatives(before, after, pointer);
        compareAdditional(before, after, pointer, oldRefs, newRefs);
        compareServerChecks(before, after, pointer);
        compareLeftovers(before, after, pointer, oldSet.has_value() || newSet.has_value());
    }

    // Every keyword no step above read, and that is not ignored: a change to one is `Unclassified`.
    void compareLeftovers(Dom const& before, Dom const& after, std::string const& pointer, bool closedSetKeys) {
        auto const leftover = [&](std::string_view key) {
            if (matches(kIgnored, key) || matches(kStepKeys, key)) {
                return false;
            }
            if (key == "anyOf" || key == "oneOf") {
                return false;
            }
            return !(closedSetKeys && (key == "enum" || key == "const"));
        };
        std::vector<std::string> seen;
        for (Dom const* node : {&before, &after}) {
            for (auto const& entry : *node->get_if<Object>()) {
                if (leftover(entry.first) && std::ranges::find(seen, entry.first) == seen.end()) {
                    seen.push_back(entry.first);
                }
            }
        }
        for (std::string const& key : seen) {
            Dom const* const was = find(before, key);
            Dom const* const now = find(after, key);
            if (was != nullptr && now != nullptr && same(expanded(*was, *_old, {}), expanded(*now, *_new, {}))) {
                continue;
            }
            std::string detail = "keyword \"" + key + "\" ";
            detail += happened(was != nullptr, now != nullptr);
            report(SchemaChangeKind::Unclassified, pointer, std::move(detail));
        }
    }

    Dom const* _old;
    Dom const* _new;
    SchemaDirection _direction;
    std::vector<SchemaChange> _changes;
    // The pairs of resolved definitions already compared, as the text of each.
    std::set<std::pair<std::string, std::string>> _compared;
};
// NOLINTEND(misc-no-recursion)

// Reads the whole text: a schema with something after it is a damaged one, not its first value.
struct WholeSchemaOpts : glz::opts {
    // Glaze's option, by its name.
    // NOLINTNEXTLINE(readability-identifier-naming): Glaze reads the option by this name
    bool validate_trailing_whitespace = true;
};
constexpr WholeSchemaOpts kWholeSchema{{glz::opts{.null_terminated = false}}};

std::expected<Dom, std::string> parse(std::string_view text, std::string_view which) {
    Dom dom{};
    if (auto const error = glz::read<kWholeSchema>(dom, text)) {
        return std::unexpected(std::string{which} + " schema is not JSON: " + glz::format_error(error, text));
    }
    // The parser takes the end of the text for the end of a value it is inside.
    if (ui::detail::nestingOf(text).open > 0) {
        return std::unexpected(std::string{which} + " schema is not JSON: the text ends inside an object or array");
    }
    if (!isObject(dom) || !Comparer::describesObject(dom)) {
        return std::unexpected(std::string{which} + " schema is not an object schema");
    }
    return dom;
}

}  // namespace

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the earlier schema, then the current one.
std::expected<std::vector<SchemaChange>, std::string> compareSchemas(std::string_view oldSchema,
                                                                     std::string_view newSchema,
                                                                     SchemaDirection direction) {
    auto const before = parse(oldSchema, "the old");
    if (!before) {
        return std::unexpected(before.error());
    }
    auto const after = parse(newSchema, "the new");
    if (!after) {
        return std::unexpected(after.error());
    }
    return Comparer{*before, *after, direction}.run();
}

bool isClassifiedSchemaKeyword(std::string_view keyword) noexcept {
    return matches(kIgnored, keyword) || matches(kStepKeys, keyword) || matches(kFormKeys, keyword);
}

}  // namespace morph::forms
