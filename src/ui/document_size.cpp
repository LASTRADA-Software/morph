// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <morph/ui/document_size.hpp>
#include <morph/ui/expression.hpp>
#include <morph/ui/value.hpp>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "expression_forms.hpp"

namespace morph::ui {

namespace {

constexpr std::size_t kNone = std::numeric_limits<std::size_t>::max();

/// @brief What a value is in the JSON.
enum class Shape : std::uint8_t {
    Scalar,  ///< A string, a number, `true`, `false` or `null`.
    Object,  ///< An object.
    Array,   ///< An array.
};

/// @brief What a value is in the document.
enum class Role : std::uint8_t {
    Structure,   ///< A part of the document that is no expression.
    Names,       ///< An object whose members are names the author chose.
    Expression,  ///< A node of an expression.
    Operands,    ///< Holds nodes of an expression and is none itself.
    Data,        ///< Belongs to a node of an expression and is not counted.
};

/// @brief One value of the text. A value comes after the one that holds it.
struct Item {
    std::size_t holder = kNone;  ///< The object or array that holds it.
    std::string_view key;        ///< Its key as written, escapes included; empty in an array.
    std::size_t index = 0;       ///< Its index in an array.
    std::size_t levels = 0;      ///< The objects and arrays it is inside, itself included.
    std::size_t members = 0;     ///< How many values it holds.
    std::size_t nodes = 0;       ///< The expression nodes in it, itself included.
    Shape shape = Shape::Scalar;
    Role role = Role::Structure;
    bool holdsInner = false;                 ///< Whether it holds an object or array.
    bool otherKeys = false;                  ///< Whether it has a key that its form does not take.
    detail::FormKeys const* form = nullptr;  ///< The expression form its keys name.
};

/// @brief Adds a value.
/// @param items The values so far.
/// @param open  The object or array that holds it, or `kNone`.
/// @param key   Its key, if it has one.
/// @param shape What it is.
void add(std::vector<Item>& items, std::size_t open, std::optional<std::string_view> key, Shape shape) {
    Item item{.holder = open, .shape = shape};
    item.levels = shape == Shape::Scalar ? 0 : 1;
    if (open != kNone) {
        Item& holder = items.at(open);
        item.levels += holder.levels;
        item.index = holder.members++;
        item.key = key.value_or(std::string_view{});
        holder.holdsInner = holder.holdsInner || shape != Shape::Scalar;
    }
    items.push_back(item);
}

/// @brief Where a string ends.
/// @param text  The text.
/// @param start The place after the quote that begins the string.
/// @return The place of the quote that ends it, or the text's end.
[[nodiscard]] std::size_t stringEnd(std::string_view text, std::size_t start) {
    std::size_t end = start;
    while (end < text.size() && text.at(end) != '"') {
        end += text.at(end) == '\\' ? 2U : 1U;
    }
    return std::min(end, text.size());
}

/// @brief Splits JSON text into its values, with a list in place of recursion, so that no depth can exhaust the stack.
/// @param text The text.
/// @return The values, each after its holder.
[[nodiscard]] std::vector<Item> itemsOf(std::string_view text) {
    std::vector<Item> items;
    std::size_t open = kNone;
    std::optional<std::string_view> key;
    for (std::size_t place = 0; place < text.size();) {
        char const character = text.at(place);
        if (character == '{' || character == '[') {
            add(items, open, std::exchange(key, std::nullopt), character == '{' ? Shape::Object : Shape::Array);
            open = items.size() - 1;
            ++place;
        } else if (character == '}' || character == ']') {
            open = open == kNone ? kNone : items.at(open).holder;
            key.reset();
            ++place;
        } else if (character == '"') {
            std::size_t const end = stringEnd(text, place + 1);
            if (open != kNone && items.at(open).shape == Shape::Object && !key) {
                key = text.substr(place + 1, end - place - 1);
            } else {
                add(items, open, std::exchange(key, std::nullopt), Shape::Scalar);
            }
            place = end + 1;
        } else if (std::string_view{" \t\r\n,:"}.contains(character)) {
            ++place;
        } else {
            add(items, open, std::exchange(key, std::nullopt), Shape::Scalar);
            place = std::min(text.find_first_of(" \t\r\n,:{}[]\"", place), text.size());
        }
    }
    return items;
}

/// @brief The form a key names, if any.
/// @param key The key.
/// @return The form, or null.
[[nodiscard]] detail::FormKeys const* formOf(std::string_view key) {
    for (detail::FormKeys const& form : detail::kForms) {
        if (form.key == key) {
            return &form;
        }
    }
    return nullptr;
}

/// @brief Whether a key of the document, or of a scope in it, holds an object of names: a query named `list` there is
///        no `list` expression.
/// @param key The key.
/// @return Whether it does.
[[nodiscard]] bool holdsNames(std::string_view key) {
    static constexpr std::array<std::string_view, 12> kNames = {"args",    "models", "state",     "let",
                                                                "queries", "params", "mutations", "components",
                                                                "parts",   "props",  "customize", "fields"};
    return std::ranges::contains(kNames, key);
}

/// @brief Whether a value of the document's structure is an expression: an object with one form's keys and no other.
///        The `if` command has that shape too, and holds lists of commands.
/// @param item The value.
/// @return Whether it is.
[[nodiscard]] bool startsExpression(Item const& item) {
    return item.shape == Shape::Object && item.form != nullptr && !item.otherKeys;
}

/// @brief What a value inside an expression node is, by the node's form and the value's key.
/// @param form The node's form.
/// @param item The value.
/// @return Its role.
[[nodiscard]] Role roleInside(detail::FormKeys const& form, Item const& item) {
    switch (form.kind) {
        case ExprKind::Call:
            return item.shape != Shape::Scalar && (item.key == "args" || item.key == "t") ? Role::Operands
                                                                                          : Role::Data;
        case ExprKind::If:
        case ExprKind::List:
        case ExprKind::Object:
            return Role::Operands;
        case ExprKind::Get:
            return item.key == "get" ? Role::Expression : Role::Data;
        case ExprKind::Map:
        case ExprKind::Filter:
        case ExprKind::Sort:
        case ExprKind::Runs:
            return item.key == "as" ? Role::Data : Role::Expression;
        case ExprKind::Literal:
        case ExprKind::Ref:
        case ExprKind::Row:
        case ExprKind::Query:
        case ExprKind::Pending:
        case ExprKind::Error:
        case ExprKind::Result:
        case ExprKind::ErrorKind:
        case ExprKind::Refusal:
        case ExprKind::Can:
        case ExprKind::Pref:
        case ExprKind::Env:
        case ExprKind::Session:
        case ExprKind::Host:
        default:
            return Role::Data;
    }
}

/// @brief What a value is, by the value that holds it.
/// @param items The values.
/// @param item  The value; its holder's role is known.
/// @return Its role.
[[nodiscard]] Role roleOf(std::vector<Item> const& items, Item const& item) {
    if (item.holder == kNone) {
        return Role::Structure;
    }
    Item const& holder = items.at(item.holder);
    switch (holder.role) {
        case Role::Expression:
            return holder.form == nullptr ? Role::Data : roleInside(*holder.form, item);
        case Role::Operands:
            return Role::Expression;
        case Role::Data:
            return Role::Data;
        case Role::Structure:
            if (item.shape == Shape::Object && holdsNames(item.key)) {
                return Role::Names;
            }
            [[fallthrough]];
        case Role::Names:
        default:
            return startsExpression(item) ? Role::Expression : Role::Structure;
    }
}

/// @brief Reads each object's form from its keys, which may stand in any order.
/// @param items The values.
void readForms(std::vector<Item>& items) {
    for (Item const& item : items) {
        if (item.holder != kNone && items.at(item.holder).shape == Shape::Object &&
            items.at(item.holder).form == nullptr) {
            items.at(item.holder).form = formOf(item.key);
        }
    }
    for (Item const& item : items) {
        if (item.holder == kNone) {
            continue;
        }
        Item& holder = items.at(item.holder);
        if (holder.shape == Shape::Object && holder.form != nullptr && item.key != holder.form->key &&
            (item.key.empty() || !std::ranges::contains(holder.form->companions, item.key))) {
            holder.otherKeys = true;
        }
        // `{"if": [condition, [commands], [commands]]}` is the command.
        if (item.shape == Shape::Array && holder.shape == Shape::Array && holder.key == "if" &&
            holder.holder != kNone) {
            items.at(holder.holder).otherKeys = true;
        }
    }
}

/// @brief A value's JSON Pointer.
/// @param items The values.
/// @param place The value.
/// @return The pointer.
[[nodiscard]] std::string pathOf(std::vector<Item> const& items, std::size_t place) {
    std::vector<std::size_t> way;
    for (; items.at(place).holder != kNone; place = items.at(place).holder) {
        way.push_back(place);
    }
    // Each step is added in place: a copy of the path at each would take the square of the depth.
    std::string path;
    for (std::size_t const step : std::views::reverse(way)) {
        Item const& item = items.at(step);
        if (items.at(item.holder).shape == Shape::Array) {
            path += pointerAppend({}, item.index);
            continue;
        }
        std::string key{item.key};
        if (key.contains('\\')) {
            if (auto const plain = parseJson("\"" + key + "\"")) {
                key = plain->get_string();
            }
        }
        path += pointerAppend({}, key);
    }
    return path;
}

}  // namespace

DocumentSize documentSize(std::string_view text) {
    std::vector<Item> items = itemsOf(text);
    readForms(items);
    for (Item& item : items) {
        item.role = roleOf(items, item);
        item.nodes = item.role == Role::Expression ? 1 : 0;
    }

    DocumentSize size{.bytes = text.size()};
    std::array<std::size_t, 2> deepest{kNone, kNone};
    std::size_t largest = kNone;
    // A value comes after its holder, so from the end each is whole before it is added to its holder.
    for (std::size_t place = items.size(); place-- > 0;) {
        Item const& item = items.at(place);
        bool const inside = item.holder != kNone && items.at(item.holder).role != Role::Structure &&
                            items.at(item.holder).role != Role::Names;
        if (inside) {
            items.at(item.holder).nodes += item.nodes;
        } else if (item.nodes > 0 && (largest == kNone || item.nodes >= items.at(largest).nodes)) {
            largest = place;
        }
        if (item.shape == Shape::Scalar || item.holdsInner) {
            continue;
        }
        if (deepest.at(0) == kNone || item.levels >= items.at(deepest.at(0)).levels) {
            deepest = {place, deepest.at(0)};
        } else if (deepest.at(1) == kNone || item.levels >= items.at(deepest.at(1)).levels) {
            deepest.at(1) = place;
        }
    }
    for (std::size_t const place : deepest) {
        if (place != kNone) {
            size.deepest.push_back({.path = pathOf(items, place), .size = items.at(place).levels});
            size.nesting = std::max(size.nesting, items.at(place).levels);
        }
    }
    if (largest != kNone) {
        size.largestExpression = {.path = pathOf(items, largest), .size = items.at(largest).nodes};
    }
    return size;
}

}  // namespace morph::ui
