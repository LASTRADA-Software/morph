// SPDX-License-Identifier: Apache-2.0

// Lowering a `tree`: the rows flattened over the open keys, each drawn with its `children`.

#include <morph/ui/tree.hpp>

#include "interpreter_detail.hpp"

namespace morph::ui::detail {

namespace {

/// What the flattening of a tree's rows gives: each visible row, and what the tree knows of it.
struct FlatTree {
    std::vector<Value> rows;
    std::vector<TreeRow> info;
};

}  // namespace

// NOLINTNEXTLINE(readability-function-cognitive-complexity): lowers one tree: the flattening, the row view, the bound properties and the three events, each reading the same expressions
Node ScreenCore::lowerTree(DocNode const& node, LowerCtx const& ctx, ElementState* element) {
    ExprPtr const rowsExpr = node.prop("rows");
    ExprPtr const nestedExpr = node.prop("nested");
    ExprPtr const expandedExpr = node.prop("expanded");
    auto rowKey = [scope = ctx.scope, bindings = ctx.bindings, keyExpr = node.prop("key")](Value const& row) -> Key {
        if (!keyExpr) {
            Value const own = rowId(row);
            return keyOf(own.isNull() ? row : own);
        }
        ScopeEnv const env{*scope, bindings.get(), &row};
        return keyOf(evaluate(*keyExpr, env));
    };
    // What was told already: the flattening runs for every property that reads it, and again after every change.
    auto const told = std::make_shared<std::set<std::string>>();
    // NOLINTNEXTLINE(readability-function-cognitive-complexity): one pass over the open keys, the rows and their children, each with its refusals
    auto const flatten = [this, ctx, rowsExpr, nestedExpr, expandedExpr, rowKey, told, path = node.path] {
        FlatTree flat;
        std::unordered_set<Key> open;
        std::unordered_set<Key> seen;
        auto const note = [&](std::string const& message, std::string_view within = {}) {
            if (told->insert(message).second) {
                report(within.empty() ? path : path + "/" + std::string{within}, message);
            }
        };
        if (expandedExpr) {
            Value const keys = evalIn(*ctx.scope, ctx.bindings.get(), expandedExpr);
            if (ValueList const* const list = keys.asList()) {
                for (Value const& item : *list) {
                    open.insert(keyOf(item));
                }
            } else if (!keys.isNull()) {
                note("`expanded` is " + canonicalJson(keys) + "; it is a list of the keys of the open rows",
                     "expanded");
            }
        }
        // NOLINTNEXTLINE(misc-no-recursion): a tree nests as deep as its data does.
        auto const add = [&](auto const& self, ValueList const& rows, int level) -> void {
            for (Value const& row : rows) {
                if (flat.rows.size() >= kClientRows) {
                    note("a tree shows at most " + groupedCount(kClientRows) + " rows; the rest are left out");
                    return;
                }
                Key const key = rowKey(row);
                if (!seen.insert(key).second) {
                    note("the tree row key " + canonicalJson(valueOfKey(key)) +
                         " is used twice; the later row and its subtree are left out");
                    continue;
                }
                Value children;
                if (nestedExpr) {
                    ScopeEnv const env{*ctx.scope, ctx.bindings.get(), &row};
                    children = evaluate(*nestedExpr, env);
                }
                ValueList const* const below = children.asList();
                bool const has = below != nullptr && !below->empty();
                bool const expanded = has && open.contains(key);
                flat.rows.push_back(row);
                flat.info.push_back(TreeRow{.key = key, .depth = level, .hasChildren = has, .expanded = expanded});
                if (expanded) {
                    self(self, *below, level + 1);
                }
            }
        };
        Value const top = evalIn(*ctx.scope, ctx.bindings.get(), rowsExpr);
        if (ValueList const* const list = top.asList()) {
            add(add, *list, 0);
        }
        return flat;
    };
    std::vector<DocNode const*> content;
    for (DocNodePtr const& child : node.nodes("children")) {
        content.push_back(child.get());
    }
    if (node.event("onMove") != nullptr) {
        // The row's content is the drag source and drop target of a move; a node of it that is one itself is taken for
        // the press that starts a drag, so the row would not move by it.
        for (DocNode const* const child : content) {
            for (std::string_view const part : {std::string_view{"drag"}, std::string_view{"drop"}}) {
                if (!child->partList(part).empty()) {
                    report(child->path + "/" + std::string{part},
                           "a tree with `onMove` moves rows by dragging their content; a row's own `" +
                               std::string{part} + "` takes the drag instead");
                }
            }
        }
    }
    auto rowView = [this, ctx, &node, content, rowKey](reactive::Signal<Value> const& row) -> Node {
        std::string key = runtime().untracked([&] { return canonicalJson(valueOfKey(rowKey(row.peek()))); });
        auto const scope = rowScope(node, ctx, row, content, std::move(key));
        LowerCtx const rowCtx{.scope = scope, .bindings = ctx.bindings, .boundary = ctx.boundary};
        std::vector<Node> children;
        children.reserve(content.size());
        for (DocNode const* const child : content) {
            children.push_back(lower(*child, rowCtx));
        }
        return holding(std::move(children), scope);
    };
    Tree spec;
    spec.model = std::make_shared<TypedForEach<Value> const>(
        [flatten] { return flatten().rows; }, [rowKey](Value const& row) { return rowKey(row); }, std::move(rowView));
    spec.rows = slotProp<std::vector<TreeRow>>([flatten] { return flatten().info; });
    if (ExprPtr const selected = node.prop("selected")) {
        spec.selected =
            slotProp<std::optional<Key>>([scope = ctx.scope, bindings = ctx.bindings, selected] -> std::optional<Key> {
                Value const value = evalIn(*scope, bindings.get(), selected);
                return value.isNull() ? std::nullopt : std::optional<Key>{keyOf(value)};
            });
    }
    spec.label = bindProp<std::string>(ctx, node.prop("label"), std::string{}, stringOf);
    if (Commands const* const commands = node.event("onToggle")) {
        spec.onToggle = [this, ctx, commands](Key const& key, bool open) {
            runEvent(commands, ctx, Value{ValueRecord{{"key", valueOfKey(key)}, {"open", Value{open}}}});
        };
    }
    if (Commands const* const commands = node.event("onSelect")) {
        spec.onSelect = [this, ctx, commands](Key const& key) { runEvent(commands, ctx, valueOfKey(key)); };
    }
    if (Commands const* const commands = node.event("onMove")) {
        spec.onMove = [this, ctx, commands](Key const& key, Key const& target, DropPosition position) {
            ValueRecord moved{
                {"key", valueOfKey(key)},
                {"target", valueOfKey(target)},
                {"position", Value{std::string{dropPositionName(position)}}},
            };
            runEvent(commands, ctx, Value{std::move(moved)});
        };
    }
    commonOf(node, ctx, element, spec.common);
    return ui::tree(std::move(spec));
}

}  // namespace morph::ui::detail
