// SPDX-License-Identifier: Apache-2.0

// Collecting a document's elements and their state: errors, table views and input values.

#include <morph/util/json_write.hpp>

#include "interpreter_grid_detail.hpp"
#include "query_holds.hpp"
#include "table_values.hpp"

namespace morph::ui::detail {

[[nodiscard]] Value filtersValueOf(table::FilterSpec const& filters) {
    auto const json = parseJson(::morph::json::write(filters).value_or("null"));
    auto read = json ? valueFromJson(*json) : std::expected<Value, std::string>{Value{}};
    ValueRecord const* const whole = read ? read->asRecord() : nullptr;
    if (whole == nullptr) {
        return Value{};
    }
    ValueRecord out = *whole;
    ValueList groups;
    if (auto const found = whole->find("groups"); found != whole->end() && found->second.asList() != nullptr) {
        for (Value const& group : *found->second.asList()) {
            ValueRecord const* const fields = group.asRecord();
            if (fields == nullptr) {
                continue;
            }
            ValueRecord kept = *fields;
            if (auto const columnId = kept.find("group");
                columnId != kept.end() && columnId->second == Value{std::string{}}) {
                kept.erase(columnId);
            }
            if (auto const columns = kept.find("columns");
                columns != kept.end() && columns->second.asList() != nullptr && columns->second.asList()->empty()) {
                kept.erase(columns);
            }
            groups.emplace_back(std::move(kept));
        }
    }
    out.insert_or_assign("groups", Value{std::move(groups)});
    return Value{std::move(out)};
}

namespace {

/// A table's `layout`, `visibleColumns` or `hiddenCount` element value. Tracked.
[[nodiscard]] Value layoutElementValue(TableConfig const& config, std::string_view name) {
    table::ColumnLayout const layout = layoutOver(config.columns, config.declaredHidden, layoutNow(config));
    if (name == "layout") {
        return layoutValueOf(layout.value());
    }
    std::vector<std::string> const visible = layout.visible();
    if (name == "hiddenCount") {
        return static_cast<std::int64_t>(layout.order().size() - visible.size());
    }
    ValueList ids;
    for (std::string const& columnId : visible) {
        ids.emplace_back(columnId);
    }
    return Value{std::move(ids)};
}

}  // namespace

// --- Declaring scopes ------------------------------------------------------------------------------------------

[[nodiscard]] ElementState* elementFor(RtScope const& scope, DocNode const& node) {
    // A scope that declares nothing (a locale scope and the scope of its mounted content) leaves its children's
    // elements to the enclosing scope, where `collect` registered them, so the lookup continues there.
    for (RtScope const* at = &scope; at != nullptr; at = at->transparent ? at->parent.get() : nullptr) {
        for (auto const& element : at->elements) {
            if (element->node == &node) {
                return element.get();
            }
        }
        if (auto const shared = at->sharedElements.find(&node); shared != at->sharedElements.end()) {
            return shared->second;
        }
    }
    return nullptr;
}

namespace {

/// @brief The transfers of the `upload` commands in a list, nested lists included.
/// @param commands The list.
/// @param out      Where the transfer ids go.
// NOLINTNEXTLINE(misc-no-recursion): one level per nested command list
void transfersOf(Commands const& commands, std::vector<std::string>& out) {
    for (Command const& command : commands) {
        if (command.kind == CommandKind::Upload && !command.transfer.empty()) {
            out.push_back(command.transfer);
        }
        transfersOf(command.commands, out);
        transfersOf(command.alternative, out);
    }
}

/// @brief What an input no expression binds holds before the user acts, and again after `reset`: a checkbox is
///        unchecked, a select with `multiple` has chosen nothing, and every other input holds no value.
/// @param node The input.
/// @return The draft.
[[nodiscard]] Value uncontrolledDraft(DocNode const& node) {
    if (node.kind == "select" && node.flag("multiple")) {
        return Value{ValueList{}};
    }
    return node.kind == "checkbox" ? Value{false} : Value{};
}

}  // namespace

namespace {

/// @brief Whether two expressions are written the same.
/// @param left  One; null for none.
/// @param right The other; null for none.
/// @return `true` when they are.
// NOLINTNEXTLINE(misc-no-recursion): an expression nests its arguments and fields.
[[nodiscard]] bool sameExpr(ExprPtr const& left, ExprPtr const& right) {
    if (left == nullptr || right == nullptr) {
        return left == right;
    }
    return left == right ||
           (left->kind == right->kind && left->literal == right->literal && left->name == right->name &&
            left->fieldPath == right->fieldPath && left->function == right->function &&
            std::ranges::equal(left->args, right->args, sameExpr) &&
            // NOLINTNEXTLINE(misc-no-recursion): as deep as the expression nests
            std::ranges::equal(left->fields, right->fields, [](auto const& one, auto const& other) {
                return one.first == other.first && sameExpr(one.second, other.second);
            }));
}

/// @brief Whether a node of a switch's case is the one its default shows, laid out for another place: the same id,
///        kind and names, and the same expressions for what it holds.
/// @param node  The case's node.
/// @param other The default's.
/// @return `true` when one state serves both.
[[nodiscard]] bool sameElement(DocNode const& node, DocNode const& other) {
    constexpr std::array<std::string_view, 12> kHeld{"value", "checked", "selected", "open",    "rows", "selection",
                                                     "sort",  "options", "schema",   "prefill", "key",  "with"};
    constexpr std::array<std::string_view, 8> kNamed{"model", "action", "form",   "field",
                                                     "table", "into",   "derive", "unit"};
    return node.kind == other.kind &&
           std::ranges::all_of(kNamed, [&](std::string_view key) { return node.name(key) == other.name(key); }) &&
           std::ranges::all_of(kHeld, [&](std::string_view key) { return sameExpr(node.prop(key), other.prop(key)); });
}

/// @brief The element of the scope around a switch that a node of one of its cases shows too. Both layouts of one
///        screen name it by one id, and only one of them is mounted at a time.
/// @param scope The case's scope.
/// @param node  The case's node.
/// @return The element; null for a node of the case's own.
[[nodiscard]] ElementState* defaultsElement(RtScope const& scope, DocNode const& node) {
    if (node.id.empty() || scope.holder == nullptr || scope.holder->kind != "switch" || scope.parent == nullptr) {
        return nullptr;
    }
    std::string const inside = pointerAppend(scope.holder->path, "default") + "/";
    for (RtScope const* at = scope.parent.get(); at != nullptr; at = at->transparent ? at->parent.get() : nullptr) {
        auto const found = at->names.find(node.id);
        if (found != at->names.end() && found->second.category == NameCategory::Element &&
            found->second.element->node->path.starts_with(inside) && sameElement(node, *found->second.element->node)) {
            return found->second.element;
        }
    }
    return nullptr;
}

}  // namespace

// NOLINTBEGIN(misc-no-recursion): a document is a tree of nodes and parts, and collecting descends it.
// NOLINTNEXTLINE(readability-function-cognitive-complexity): one case per kind of node and part.
void ScreenCore::collect(DocNode const& node, RtScope& scope, std::vector<Commands const*>& commands,
                         std::vector<Hider>& hiders) {
    KindSpec const* const spec = findKind(node.kind, false);
    if (ElementState* const shared = defaultsElement(scope, node)) {
        NameRef name;
        name.category = NameCategory::Element;
        name.element = shared;
        scope.names.insert_or_assign(node.id, name);
        scope.sharedElements.insert_or_assign(&node, shared);
    } else if (!node.id.empty() || statefulKind(node.kind)) {
        auto element = std::make_unique<ElementState>(runtime());
        element->node = &node;
        element->scope = &scope;
        element->hiders = hiders;
        if (!node.id.empty()) {
            NameRef name;
            name.category = NameCategory::Element;
            name.element = element.get();
            scope.names.insert_or_assign(node.id, name);
        }
        wireErrors(*element);
        auto const flagOf = [&scope, &node](std::string_view key) -> reactive::Computed<Value>* {
            ExprPtr const expr = node.prop(key);
            if (expr == nullptr) {
                return nullptr;
            }
            return &scope.nodes.computed([&scope, expr] {
                Value const value = evalIn(scope, nullptr, expr);
                bool const* const flag = value.asBool();
                return Value{flag != nullptr && *flag};
            });
        };
        element->visible = flagOf("visible");
        element->enabled = flagOf("enabled");
        element->openNow = node.kind == "dialog" || node.kind == "drawer" ? flagOf("open") : nullptr;
        scope.elements.push_back(std::move(element));
    }
    bool const createsScope = spec != nullptr && (spec->flags & kScope) != 0;
    for (auto const& [key, list] : node.events) {
        KeySpec const* const keyed = spec == nullptr ? nullptr : keySpec(*spec, key);
        if (!createsScope || keyed == nullptr || (keyed->flags & kInner) == 0) {
            commands.push_back(&list);
        }
    }
    for (auto const& [chord, list] : node.keys) {
        static_cast<void>(chord);
        commands.push_back(&list);
    }
    bool const hides = node.prop("visible") != nullptr;
    if (hides) {
        hiders.push_back(Hider{.node = &node, .part = {}});
    }
    // A `custom` node holds its component fallback's scope and a `place` its part's, which `ready` walks while the
    // node is shown.
    bool holdsScopes = createsScope || node.kind == "custom" || node.kind == "place";
    for (auto const& [key, nodes] : node.children) {
        KeySpec const* const keyed = spec == nullptr ? nullptr : keySpec(*spec, key);
        if (createsScope && keyed != nullptr && (keyed->flags & kInner) != 0) {
            continue;
        }
        bool const fallback = node.kind == "switch" && key == "default";
        bool const sometimes = node.kind == "boundary" || (node.kind == "table" && key == "empty");
        if (fallback) {
            hiders.push_back(Hider{.node = &node, .whileCaseShown = true, .part = {}});
        } else if (sometimes) {
            hiders.push_back(Hider{.node = &node, .part = key});
        }
        for (DocNodePtr const& child : nodes) {
            collect(*child, scope, commands, hiders);
        }
        if (fallback || sometimes) {
            hiders.pop_back();
        }
    }
    for (auto const& [key, parts] : node.parts) {
        static_cast<void>(key);
        for (DocNodePtr const& part : parts) {
            holdsScopes = collectPart(*part, scope, commands, hiders) || holdsScopes;
        }
    }
    // The scopes this node holds are mounted later; `ready` reads here whether they are shown.
    if (holdsScopes) {
        scope.holderChains.insert_or_assign(&node, hiders);
    }
    if (hides) {
        hiders.pop_back();
    }
}

// The parts of a part, a menu entry's own entries among them, are in the scope too.
bool ScreenCore::collectPart(DocNode const& part, RtScope& scope, std::vector<Commands const*>& commands,
                             std::vector<Hider>& hiders) {
    KindSpec const* const partSpec = findKind(part.kind, true);
    if (partSpec != nullptr && (partSpec->flags & kScope) != 0) {
        return true;
    }
    for (auto const& [event, list] : part.events) {
        static_cast<void>(event);
        commands.push_back(&list);
    }
    bool const partHides = part.prop("visible") != nullptr;
    if (partHides) {
        hiders.push_back(Hider{.node = &part, .part = {}});
    }
    for (auto const& [childKey, nodes] : part.children) {
        KeySpec const* const keyed = partSpec == nullptr ? nullptr : keySpec(*partSpec, childKey);
        if (keyed != nullptr && (keyed->flags & kInner) != 0) {
            continue;
        }
        for (DocNodePtr const& child : nodes) {
            collect(*child, scope, commands, hiders);
        }
    }
    bool holdsScopes = false;
    for (auto const& [key, parts] : part.parts) {
        static_cast<void>(key);
        for (DocNodePtr const& inner : parts) {
            holdsScopes = collectPart(*inner, scope, commands, hiders) || holdsScopes;
        }
    }
    if (partHides) {
        hiders.pop_back();
    }
    return holdsScopes;
}

// NOLINTEND(misc-no-recursion)

// NOLINTNEXTLINE(readability-function-cognitive-complexity): one section per kind of declaration.
void ScreenCore::declare(RtScope& scope, ScopeDecl const* decl, std::vector<DocNode const*> const& content,
                         std::vector<Commands const*> const& commands) {
    std::vector<Commands const*> lists = commands;
    std::vector<Hider> hiders;
    for (DocNode const* const node : content) {
        collect(*node, scope, lists, hiders);
    }
    if (decl != nullptr) {
        for (MutationDecl const& mutation : decl->mutations) {
            lists.push_back(&mutation.onSuccess);
            lists.push_back(&mutation.onError);
        }
        for (WatchDecl const& watch : decl->watches) {
            lists.push_back(&watch.body);
        }
    }
    std::vector<std::string> transferIds;
    for (Commands const* const list : lists) {
        transfersOf(*list, transferIds);
    }
    for (std::string const& transferId : transferIds) {
        if (scope.names.contains(transferId)) {
            continue;
        }
        scope.transfers.push_back(std::make_unique<TransferState>(runtime()));
        NameRef name;
        name.category = NameCategory::Transfer;
        name.transfer = scope.transfers.back().get();
        scope.names.insert_or_assign(transferId, name);
    }
    if (decl != nullptr) {
        for (ModelDecl const& model : decl->models) {
            auto alias = std::make_unique<ModelAlias>();
            alias->decl = &model;
            alias->mode = model.instance;
            if (alias->mode == InstanceMode::Default) {
                std::optional<ModelInfo> const info =
                    session.options().catalog.model ? session.options().catalog.model(model.type) : std::nullopt;
                alias->mode = info && info->stateless ? InstanceMode::Shared : InstanceMode::Private;
            }
            ModelAlias* const raw = alias.get();
            switch (raw->mode) {
                case InstanceMode::Keyed:
                    raw->token = &scope.nodes.computed([&scope, raw] -> std::string {
                        std::string const key = instanceKeyText(evalIn(scope, nullptr, raw->decl->key));
                        return key.empty() ? std::string{} : "shared:" + key;
                    });
                    break;
                case InstanceMode::Shared:
                    raw->token = &scope.nodes.computed([] { return std::string{"shared"}; });
                    break;
                case InstanceMode::Borrowed: {
                    auto const found = borrowed.find(model.name);
                    std::string token = found == borrowed.end() ? std::string{} : found->second.token;
                    raw->token = &scope.nodes.computed([token = std::move(token)] { return token; });
                    break;
                }
                case InstanceMode::Private:
                case InstanceMode::Default:
                default: {
                    std::string token = session.privateToken();
                    raw->token = &scope.nodes.computed([token = std::move(token)] { return token; });
                    break;
                }
            }
            NameRef name;
            name.category = NameCategory::Model;
            name.model = raw;
            scope.names.insert_or_assign(model.name, name);
            scope.models.push_back(std::move(alias));
        }
        for (LetDecl const& let : decl->lets) {
            NameRef name;
            name.category = NameCategory::Let;
            name.letExpr = let.value;
            name.let = &scope.nodes.computed([&scope, expr = let.value] { return evalIn(scope, nullptr, expr); });
            scope.names.insert_or_assign(let.name, name);
        }
        for (StateDecl const& state : decl->state) {
            auto slot = std::make_unique<StateSlot>();
            slot->decl = &state;
            slot->scope = &scope;
            NameRef name;
            name.category = NameCategory::State;
            name.state = slot.get();
            scope.names.insert_or_assign(state.name, name);
            scope.states.push_back(std::move(slot));
        }
        auto const aliasOf = [&scope](std::string const& model) -> ModelAlias* {
            NameRef const* const found = scope.find(model);
            return found != nullptr && found->category == NameCategory::Model ? found->model : nullptr;
        };
        for (QueryDecl const& query : decl->queries) {
            scope.queries.push_back(std::make_unique<QueryRuntime>(query, scope, aliasOf(query.model)));
            NameRef name;
            name.category = NameCategory::Query;
            name.query = scope.queries.back().get();
            scope.names.insert_or_assign(query.name, name);
        }
        for (MutationDecl const& mutation : decl->mutations) {
            scope.mutations.push_back(std::make_unique<MutationRuntime>(mutation, scope, aliasOf(mutation.model)));
            NameRef name;
            name.category = NameCategory::Mutation;
            name.mutation = scope.mutations.back().get();
            scope.names.insert_or_assign(mutation.name, name);
        }
    }
    for (auto const& slot : scope.states) {
        initState(scope, *slot);
    }
    for (auto const& element : scope.elements) {
        wireElement(*element);
    }
    if (decl == nullptr) {
        return;
    }
    for (CheckDecl const& check : decl->checks) {
        auto made = std::make_unique<CheckRuntime>();
        made->decl = &check;
        made->failing = &scope.nodes.computed([&scope, expr = check.assertion] {
            Value const asserted = evalIn(scope, nullptr, expr);
            bool const* const flag = asserted.asBool();
            return flag != nullptr && !*flag;
        });
        made->message = &scope.nodes.computed(
            [&scope, expr = check.message] { return textOf(evalIn(scope, nullptr, expr), scope.formatting()); });
        for (std::string const& target : check.targets) {
            NameRef const* const found = scope.find(target);
            if (found != nullptr && found->category == NameCategory::Element) {
                found->element->checks.push_back(made.get());
                made->targets.push_back(found->element);
                found->element->checksVersion.set(found->element->checksVersion.peek() + 1);
            }
        }
        scope.checks.push_back(std::move(made));
    }
    for (auto const& query : scope.queries) {
        query->start();
    }
    for (WatchDecl const& watch : decl->watches) {
        auto& source = scope.nodes.computed([&scope, expr = watch.on] { return evalIn(scope, nullptr, expr); });
        scope.nodes.effect([this, &scope, &source, watched = &watch, first = true] mutable {
            static_cast<void>(source.get());
            if (first) {
                first = false;
                return;
            }
            bool const user = session.lastWriteByUser();
            if (watched->source == WatchSource::User && !user) {
                return;
            }
            runtime().untracked([&] {
                CommandCtx const ctx{
                    .scope = scope.shared_from_this(),
                    .bindings = std::make_shared<Bindings>(),
                    .cancelClose = std::make_shared<bool>(false),
                    .boundary = nullptr,
                };
                if (user) {
                    session.asUser([&] { runList(watched->body, ctx, {}); });
                } else {
                    runList(watched->body, ctx, {});
                }
                // What the commands wrote back is what the next change is compared with: the value that woke this
                // watch may come again.
                static_cast<void>(source.get());
            });
        });
    }
}

[[nodiscard]] DateReading dateInstantOf(Value const& value, std::int32_t offsetMinutes) {
    DateValue const reading = readDateValue(value);
    switch (reading.form) {
        case DateForm::Absent:
            return {};
        case DateForm::Date:
            return {
                .instant = time::DateTime{std::chrono::sys_days{reading.date} - std::chrono::minutes{offsetMinutes}},
            };
        case DateForm::Timestamp:
        case DateForm::InstantText:
            return {.instant = reading.instant};
        case DateForm::Unreadable:
        default:
            return {.instant = std::nullopt, .readable = false};
    }
}

[[nodiscard]] std::string dateTextOf(time::DateTime const& instant, std::int32_t offsetMinutes) {
    auto const local = instant.value + std::chrono::minutes{offsetMinutes};
    std::chrono::year_month_day const date{std::chrono::floor<std::chrono::days>(local)};
    return std::format("{:04}-{:02}-{:02}", static_cast<int>(date.year()), static_cast<unsigned>(date.month()),
                       static_cast<unsigned>(date.day()));
}

[[nodiscard]] int placesOf(Value const& value, FormatContext const& format) {
    static_cast<void>(format);  // Only to fit `bindProp`'s converter signature.
    std::int64_t const* const whole = value.asInt();
    if (whole == nullptr || *whole < 0) {
        return -1;
    }
    return static_cast<int>(std::min<std::int64_t>(*whole, math::kMaxDecimalPlaces));
}

namespace {

/// @brief The fraction digits of a number as typed in the active locale.
/// @param text   The typed text.
/// @param format The formatting facts.
/// @return The digits after the decimal separator; 0 for a text that is not a number, which no places rule judges.
[[nodiscard]] std::size_t fractionDigits(std::string_view text, FormatContext const& format) {
    std::optional<std::string> const canonical = render::normalizeLocaleNumber(text, withoutGrouping(format.numeric));
    if (!canonical.has_value()) {
        return 0;
    }
    auto const dot = canonical->find('.');
    return dot == std::string::npos ? 0 : canonical->size() - dot - 1;
}

/// @brief Whether two values show the same in an input: by text for a text input, by instant for a date input, by
///        value otherwise.
/// @param kind   The input's kind.
/// @param lhs    One value.
/// @param rhs    The other.
/// @param format The formatting facts.
/// @return It.
[[nodiscard]] bool sameShown(std::string_view kind, Value const& lhs, Value const& rhs, FormatContext const& format) {
    if (kind == "textInput" || kind == "filePicker" || kind == "colorInput") {
        return textOf(lhs, format) == textOf(rhs, format);
    }
    if (kind == "dateTimeInput") {
        return dateInstantOf(lhs, format.utcOffsetMinutes).instant ==
               dateInstantOf(rhs, format.utcOffsetMinutes).instant;
    }
    if (kind == "slider") {
        // A slider holds whole numbers, and a bound value can be the same number of another kind.
        return intOf(lhs, 0) == intOf(rhs, 0);
    }
    return lhs == rhs;
}

}  // namespace

[[nodiscard]] Value optionKey(Value const& option) {
    if (option.asRecord() == nullptr) {
        return option;
    }
    for (std::string_view const field : {"key", "id", "value"}) {
        if (Value const* const found = option.field(field)) {
            return *found;
        }
    }
    return Value{};
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): one rule per source of an error.
void ScreenCore::wireErrors(ElementState& element) {
    RtScope& scope = *element.scope;
    element.ownErrors = &scope.nodes.computed([this, &element] -> Value {
        static_cast<void>(element.checksVersion.get());
        DocNode const& field = *element.node;
        RtScope const& owner = *element.scope;
        std::vector<std::string> errors;
        // A group's `required` is its legend's mark only: a group has no value, so no `Required` is derived from it.
        if (ExprPtr const required = field.kind != "group" ? field.prop("required") : nullptr) {
            Value const requiredNow = evalIn(owner, nullptr, required);
            bool const* const flag = requiredNow.asBool();
            if (flag != nullptr && *flag && !engaged(inputValue(element))) {
                errors.emplace_back("Required");
            }
        }
        for (std::string& text : stringsOf(evalIn(owner, nullptr, field.prop("errors")))) {
            errors.push_back(std::move(text));
        }
        if (ExprPtr const places = field.kind == "textInput" ? field.prop("decimals") : nullptr) {
            int const allowed = placesOf(evalIn(owner, nullptr, places), session.formatting());
            if (allowed >= 0 && fractionDigits(textOf(inputValue(element), session.formatting()),
                                               session.formatting()) > static_cast<std::size_t>(allowed)) {
                // The key and fallback of a form field's `too-precise`, so both read alike in any language.
                errors.emplace_back(render::resolveText(session.formatting().translations, session.formatting().locale,
                                                        std::nullopt, "morph.forms.error.too-precise",
                                                        "Too many decimal places"));
            }
        }
        if (!field.id.empty()) {
            std::vector<std::string> const path{"errors", field.id};
            for (auto const& query : owner.queries) {
                for (std::string& text : stringsOf(walk(query->value(), path))) {
                    errors.push_back(std::move(text));
                }
            }
        }
        for (CheckRuntime const* const check : element.checks) {
            if (check->failing->get()) {
                errors.push_back(check->message->get());
            }
        }
        return listOfStrings(errors);
    });
    element.errors = &scope.nodes.computed([&element] -> Value {
        std::string const& name = element.node->id;
        std::vector<std::string> errors = stringsOf(element.ownErrors->get());
        // A reply names a field by its name: the element of that name nearest to the mutation's scope is meant. The
        // rows of a list each have one, so a reply of a mutation outside a row names none of them.
        std::vector<std::string> const path{"errors", name};
        for (RtScope const* at = name.empty() ? nullptr : element.scope; at != nullptr; at = at->parent.get()) {
            if (at != element.scope && at->names.contains(name)) {
                break;
            }
            for (auto const& mutation : at->mutations) {
                for (std::string& text : stringsOf(walk(mutation->result(), path))) {
                    errors.push_back(std::move(text));
                }
            }
            if (at->row != nullptr) {
                break;
            }
        }
        return listOfStrings(errors);
    });
}

void ScreenCore::noteEdited(ElementState& element) const {
    element.edited.set(runtime().untracked([&] {
        return element.bound == nullptr ||
               !sameShown(element.node->kind, element.draft.peek(), element.bound->get(), session.formatting());
    }));
}

void ScreenCore::partShown(LowerCtx const& ctx, DocNode const& node, std::string_view part,
                           std::function<bool()> shown) {
    // The scope whose elements the node's content was collected into.
    RtScope* holder = ctx.scope.get();
    while (holder->transparent && holder->parent != nullptr) {
        holder = holder->parent.get();
    }
    holder->partsShown.insert_or_assign({&node, part}, std::move(shown));
}

// NOLINTNEXTLINE(readability-convert-member-functions-to-static): wires an element of this screen, as its siblings do
void ScreenCore::followFormat(ElementState& element, LowerCtx const& ctx) {
    for (RtScope const* at = ctx.scope.get(); at != nullptr && at != element.scope; at = at->parent.get()) {
        if (at->localeFormat == nullptr) {
            continue;
        }
        // Of the scope lowered in, which is destroyed before the locale scope around it and the element's own.
        ctx.scope->nodes.effect([&element, facts = at->localeFormat] {
            std::shared_ptr<FormatContext const> const now = facts->get();
            element.format.set(now);
        });
        return;
    }
    element.format.set(nullptr);
}

// NOLINTNEXTLINE(readability-convert-member-functions-to-static): as `followFormat`
LowerCtx ScreenCore::keptLower(ElementState& element, LowerCtx const& ctx) const {
    if (element.lowered == nullptr) {
        element.lowered = std::make_shared<DetachedLower>();
    }
    // Without `latest`: `ctx` may be the one this returned for an outer part, and what is held would then hold itself.
    *element.lowered =
        DetachedLower{.scope = ctx.scope, .bindings = ctx.bindings, .boundary = ctx.boundary, .latest = nullptr};
    LowerCtx kept = ctx;
    kept.latest = element.lowered;
    return kept;
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): one case per kind of element.
void ScreenCore::wireElement(ElementState& element) {
    DocNode const& node = *element.node;
    RtScope& scope = *element.scope;
    std::string_view const kind = node.kind;
    if (kind == "form") {
        wireForm(element);
        return;
    }
    if (kind == "collection" || kind == "wizard") {
        wireComposite(element);
        return;
    }
    if (kind == "table" && !node.name("model").empty()) {
        wireModelTable(element);
        return;
    }
    bool const input = kind == "textInput" || kind == "checkbox" || kind == "select" || kind == "dateTimeInput" ||
                       kind == "slider" || kind == "filePicker" || kind == "colorInput";
    if (input) {
        std::string_view key = "value";
        if (kind == "checkbox") {
            key = "checked";
        } else if (kind == "select") {
            key = "selected";
        }
        ExprPtr const expr = kind == "filePicker" ? nullptr : node.prop(key);
        bool const controlled = expr && (expr->kind != ExprKind::Literal || !expr->literal.isNull());
        if (controlled) {
            element.bound = &scope.nodes.computed([&scope, expr] { return evalIn(scope, nullptr, expr); });
            element.draft.set(runtime().untracked([&] { return element.bound->get(); }));
            scope.nodes.effect([this, &element, kind] {
                Value const bound = element.bound->get();
                runtime().untracked([&] {
                    if (!element.edited.peek()) {
                        // The field shows a value that changed in place of what was typed.
                        if (element.draft.peek() != bound) {
                            element.unreadable.set(false);
                        }
                        element.draft.set(bound);
                    } else if (sameShown(kind, element.draft.peek(), bound, session.formatting())) {
                        element.edited.set(false);
                    }
                });
            });
            // Text a language wrote is another number in the next: an input whose entry its value took shows the value
            // again when the formatting changes, and it is left as typed until then.
            scope.nodes.effect([this, &element, first = true] mutable {
                static_cast<void>(session.formattingHandle());
                if (std::exchange(first, false)) {
                    return;
                }
                runtime().untracked([&] {
                    if (!element.edited.peek()) {
                        element.draft.set(element.bound->get());
                    }
                });
            });
        } else {
            element.draft.set(uncontrolledDraft(node));
        }
    }
    if (kind == "select") {
        element.rows =
            &scope.nodes.computed([&element, expr = node.prop("options")] { return evalOf(element, nullptr, expr); });
        if (element.bound == nullptr && node.name("onStale") == "clear") {
            scope.nodes.effect([this, &element] {
                Value const options = element.rows->get();
                runtime().untracked([&] {
                    Value const selected = element.draft.peek();
                    if (selected.isNull()) {
                        return;
                    }
                    // No list is no answer about the selection: the query failed or is idle, and may bring it again.
                    ValueList const* const items = options.asList();
                    if (items == nullptr) {
                        return;
                    }
                    auto const offered = [&](Value const& key) {
                        return std::ranges::any_of(*items,
                                                   [&](Value const& option) { return optionKey(option) == key; });
                    };
                    if (ValueList const* const chosen = selected.asList()) {
                        ValueList left;
                        std::ranges::copy_if(*chosen, std::back_inserter(left), offered);
                        if (left.size() != chosen->size()) {
                            element.draft.set(Value{std::move(left)});
                        }
                        return;
                    }
                    bool const kept = offered(selected);
                    if (!kept) {
                        // Not a write of its own: it is the user's when the change that took the option away was.
                        element.draft.set(Value{});
                    }
                });
            });
        }
    }
    // A bound sort is controlled as a bound selection is: any expression but a literal `null` binds it. A form grid
    // binds its sort as a rows table does.
    bool const formGrid = kind == "table" && !node.name("form").empty();
    if (formGrid || (kind == "table" && node.prop("rows"))) {
        ExprPtr const sort = node.prop("sort");
        if (sort && (sort->kind != ExprKind::Literal || !sort->literal.isNull())) {
            element.sortBound = &scope.nodes.computed([&scope, sort] { return evalIn(scope, nullptr, sort); });
        }
    }
    if (kind == "table" && node.prop("rows")) {
        element.rows =
            &scope.nodes.computed([&element, expr = node.prop("rows")] { return evalOf(element, nullptr, expr); });
        // A bound selection is controlled, as a select's `selected` is: any expression but a literal `null` binds it.
        ExprPtr const selection = node.prop("selection");
        if (selection && (selection->kind != ExprKind::Literal || !selection->literal.isNull())) {
            element.bound = &scope.nodes.computed([&scope, selection] { return evalIn(scope, nullptr, selection); });
        }
        element.rowsTable = makeRowsTable(element, nullptr, true);
        element.view = element.rowsTable->view.get();
    }
}

[[nodiscard]] Value tableSort(ElementState const& element) {
    return element.sortBound != nullptr ? element.sortBound->get() : element.sort.get();
}

namespace {

/// @brief A table's page values: `viewCount` (the rows it orders, every page), `page`, `pageCount`, and
///        `pageFirst` and `pageLast`, the 1-based positions of the page's first and last rows, both 0 when there are
///        none. A table that does not page reads page 0 of 1, over every row.
/// @param element The table's element.
/// @param name    The value's name.
/// @return The value. Tracked.
[[nodiscard]] Value tablePageValue(ElementState const& element, std::string_view name) {
    if (element.view == nullptr) {
        return name == tableValue("pageCount") ? std::int64_t{1} : std::int64_t{0};
    }
    TableView const& view = element.view->get();
    if (name == tableValue("viewCount")) {
        return static_cast<std::int64_t>(view.rows.size());
    }
    if (name == tableValue("page")) {
        return view.page;
    }
    if (name == tableValue("pageCount")) {
        return view.pageCount;
    }
    bool const none = view.first == view.last;
    if (name == tableValue("pageFirst")) {
        return none ? std::int64_t{0} : static_cast<std::int64_t>(view.first + 1);
    }
    return static_cast<std::int64_t>(view.last);
}

/// @brief A model-backed table's own element values, read from its rows: `viewCount` (the reply's total, `null`
///        before the first), `viewCountKind` (`exact` or `atLeast`), `undecided`, `awaiting`, `failed`, `pending`
///        (its description or a fetch in flight) and `error`.
/// @param table The table.
/// @param name  The value's name.
/// @return The value; nothing for a value the table shares with a table over `rows`. Tracked.
[[nodiscard]] std::optional<Value> modelTableValue(ModelTable const& table, std::string_view name) {
    static_cast<void>(table.version.get());
    auto const strings = [](std::vector<std::string> const& list) {
        ValueList out;
        for (std::string const& item : list) {
            out.emplace_back(item);
        }
        return Value{std::move(out)};
    };
    TableCountsView const counts = table.rows->counts();
    if (name == tableValue("viewCount")) {
        return counts.view.known ? Value{counts.view.rows} : Value{};
    }
    if (name == tableValue("viewCountKind")) {
        if (!counts.view.known) {
            return Value{};
        }
        return Value{std::string{counts.view.kind == table::TotalKind::AtLeast ? "atLeast" : "exact"}};
    }
    if (name == tableValue("undecided")) {
        return Value{counts.undecided};
    }
    if (name == tableValue("awaiting")) {
        return strings(counts.awaiting);
    }
    if (name == tableValue("failed")) {
        return strings(counts.failed);
    }
    if (name == tableValue("pending")) {
        return Value{counts.pending || (table.describe != nullptr && table.describe->pending())};
    }
    if (name == tableValue("error")) {
        if (auto const& error = table.window->error()) {
            return Value{error->message};
        }
        return table.describe != nullptr ? table.describe->error() : Value{};
    }
    return std::nullopt;
}

/// @brief The sortable column part of a table with the id @p columnId.
/// @param table    The table.
/// @param columnId The column's id.
/// @return The part, or `nullptr` when no sortable column has that id.
[[nodiscard]] DocNode const* sortableColumn(DocNode const& table, std::string_view columnId) {
    for (DocNodePtr const& column : table.partList("columns")) {
        if (column->id == columnId && column->flag("sortable")) {
            return column.get();
        }
    }
    return nullptr;
}

}  // namespace

[[nodiscard]] std::optional<std::vector<SortKey>> sortKeysOf(DocNode const& table, Value const& sort) {
    std::vector<SortKey> keys;
    if (sort.isNull()) {
        return keys;
    }
    ValueList const* const items = sort.asList();
    if (items == nullptr) {
        return std::nullopt;
    }
    for (Value const& item : *items) {
        Value const* const column = item.field("column");
        Value const* const direction = item.field("direction");
        std::string const* const columnId = column == nullptr ? nullptr : column->asString();
        std::string const* const way = direction == nullptr ? nullptr : direction->asString();
        DocNode const* const part = columnId == nullptr ? nullptr : sortableColumn(table, *columnId);
        if (part == nullptr || way == nullptr || (*way != "asc" && *way != "desc")) {
            return std::nullopt;
        }
        keys.push_back(SortKey{.column = part, .descending = *way == "desc"});
    }
    return keys;
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): builds the table's view from the page and the groups in one pass, a heading before the first row of each group
TableView ScreenCore::tableView(RowsTable const& table) {
    static_cast<void>(table.version.get());
    DocNode const& node = *table.node;
    RtScope const& scope = *table.where;
    Bindings const* const bindings = table.bindings.get();
    TableView view;
    if (!table.engine->restoring()) {
        table::Engine const& engine = table.engine->engine();
        std::size_t const count = engine.viewRowCount();
        view.rows.reserve(count);
        for (std::size_t index = 0; index < count; ++index) {
            std::optional<TableRowRef> const ref = table.engine->row(static_cast<std::int64_t>(index));
            view.rows.push_back(ref ? ref->row : Value{});
            if (table.grouped) {
                std::optional<std::size_t> const sourceRow = engine.sourceRowOf(index);
                view.runOf.push_back(sourceRow ? table.source->runOf(*sourceRow) : 0);
            }
        }
        if (table.grouped && count > 0) {
            std::span<Value const> const runs = table.source->runRecords();
            view.runs.assign(runs.begin(), runs.end());
        }
    }
    view.last = view.rows.size();
    ExprPtr const sizeExpr = node.prop("pageSize");
    if (!sizeExpr) {
        return view;
    }
    // A `pageSize` of `null` does not page; one that is no positive integer is reported and does not page either.
    Value const size = evalIn(scope, bindings, sizeExpr);
    std::int64_t const* const perPage = size.asInt();
    if (size.isNull() || perPage == nullptr || *perPage < 1) {
        if (!size.isNull()) {
            report(pointerAppend(node.path, "pageSize"),
                   "pageSize is " + canonicalJson(size) + "; a page holds a positive whole number of rows");
        }
        return view;
    }
    // A `page` of `null` is the first; one that is negative or not a whole number is reported and shows the first.
    // One past the last is the last: a filter that shrinks the rows under the user is normal, not an error.
    std::int64_t asked = 0;
    if (ExprPtr const pageExpr = node.prop("page")) {
        Value const page = evalIn(scope, bindings, pageExpr);
        std::int64_t const* const index = page.asInt();
        if (index != nullptr && *index >= 0) {
            asked = *index;
        } else if (!page.isNull()) {
            report(pointerAppend(node.path, "page"),
                   "page is " + canonicalJson(page) + "; a page is a whole number from 0");
        }
    }
    auto const total = static_cast<std::int64_t>(view.rows.size());
    view.pageCount = std::max<std::int64_t>(1, (total + *perPage - 1) / *perPage);
    view.page = std::min(asked, view.pageCount - 1);
    view.first = static_cast<std::size_t>(std::min(total, view.page * *perPage));
    view.last = static_cast<std::size_t>(std::min(total, (view.page + 1) * *perPage));
    return view;
}

[[nodiscard]] TableSelection selectionNow(ElementState const& element) {
    if (element.modelTable != nullptr) {
        if (auto const& view = element.modelTable->viewSelection.get()) {
            return *view;
        }
    }
    TableSelection out;
    if (Value const itemsValue = tableSelection(element); ValueList const* const items = itemsValue.asList()) {
        for (Value const& item : *items) {
            out.keys.push_back(keyOf(item));
        }
    }
    return out;
}

[[nodiscard]] Value tableSelection(ElementState const& element) {
    if (element.bound == nullptr) {
        return element.selection.get();
    }
    Value const bound = element.bound->get();
    return bound.asList() != nullptr ? bound : Value{ValueList{}};
}

[[nodiscard]] Value jsonTextValue(std::string_view text) {
    auto const json = parseJson(text);
    if (!json) {
        return Value{};
    }
    auto value = valueFromJson(*json);
    return value ? *std::move(value) : Value{};
}

namespace {

/// @brief One field of a form as a record: `value` (the encoded value, `null` while blank or invalid), `draft` (the
///        text), `valid`, `required`, `visible`, `readonly` and `errors`. Tracked.
/// @param field The field.
/// @return The record.
[[nodiscard]] Value formFieldValue(forms::FieldState const& field) {
    ValueRecord record;
    forms::Encoding const& encoding = field.encoded().get();
    Value value;
    if (encoding.has_value() && encoding->has_value()) {
        value = (*encoding)->value.isNull() ? jsonTextValue((*encoding)->json) : (*encoding)->value;
    }
    std::optional<std::string> const error = field.shownError();
    record.insert_or_assign("value", std::move(value));
    record.insert_or_assign("draft", Value{field.spec().kind == forms::FieldKind::Object ||
                                                   field.spec().kind == forms::FieldKind::ObjectArray
                                               ? std::string{}
                                               : field.draft()});
    record.insert_or_assign("valid", Value{!error.has_value()});
    record.insert_or_assign("required", Value{field.required().get()});
    record.insert_or_assign("visible", Value{field.visible().get()});
    record.insert_or_assign("readonly", Value{field.readonly().get()});
    record.insert_or_assign("errors", error.has_value() ? Value{ValueList{Value{*error}}} : Value{ValueList{}});
    return Value{std::move(record)};
}

/// @brief A form's element values (spec 5 §6): `ready`, `body` (the record the form would submit, `null` while not
///        ready), `submitted` (whether a submission was sent), `pending`, and each field by its wire name. Tracked.
/// @param element The form's element.
/// @param name    The value's name.
/// @return The value; `null` for a name the form does not have, or a form without a session.
[[nodiscard]] Value formValue(ElementState const& element, std::string_view name) {
    forms::FormSession const* const form = element.form.get();
    if (form == nullptr) {
        return Value{};
    }
    if (name == "ready") {
        return form->ready();
    }
    if (name == "body") {
        std::optional<std::string> const body = form->body();
        return body.has_value() ? jsonTextValue(*body) : Value{};
    }
    if (name == "submitted") {
        return form->submitAttempts() > 0;
    }
    if (name == "pending") {
        return form->pending();
    }
    for (auto const& field : form->fields()) {
        if (field->spec().name == name) {
            return formFieldValue(*field);
        }
    }
    return Value{};
}

}  // namespace

Value ScreenCore::inputValue(ElementState const& element) const {
    std::string_view const kind = element.node->kind;
    if (kind == "checkbox") {
        return elementValue(element, "checked");
    }
    if (kind == "select") {
        return elementValue(element, "selected");
    }
    return elementValue(element, "value");
}

// NOLINTNEXTLINE(misc-no-recursion,readability-function-cognitive-complexity): one case per element value.
Value ScreenCore::elementValue(ElementState const& element, std::string_view name) const {
    DocNode const& node = *element.node;
    RtScope const& scope = *element.scope;
    std::string_view const kind = node.kind;
    auto const errors = [&] -> Value { return element.errors->get(); };
    auto const count = [](Value const& list) -> Value {
        ValueList const* const items = list.asList();
        return static_cast<std::int64_t>(items == nullptr ? 0 : items->size());
    };
    if (name == "visible") {
        return element.visible == nullptr ? Value{true} : element.visible->get();
    }
    if (name == "enabled") {
        return element.enabled == nullptr ? Value{true} : element.enabled->get();
    }
    if (name == "errors") {
        return errors();
    }
    if (name == "valid") {
        Value const current = errors();
        ValueList const* const items = current.asList();
        return items == nullptr || items->empty();
    }
    if (name == "shownErrors") {
        RtScope const& policy = scope.policyScope();
        std::string const mode = policy.showErrors.empty() ? _doc->showErrors : policy.showErrors;
        bool const submittedNow = policy.submitted != nullptr && policy.submitted->get();
        if (mode == "always" || (mode == "submit" && submittedNow) ||
            (mode != "submit" && (submittedNow || element.touched.get() || touchedWithin(element)))) {
            return errors();
        }
        return Value{ValueList{}};
    }
    if (kind == "dialog" || kind == "drawer") {
        if (name == "open") {
            return element.openNow != nullptr ? element.openNow->get() : Value{element.open.get()};
        }
        if (name == "ready") {
            RtScope const* const inner = element.inner.get();
            return inner != nullptr && inner->ready();
        }
        if (name == "submitted") {
            return element.submitted.get();
        }
        return Value{};
    }
    if (kind == "table" &&
        (name == tableValue("layout") || name == tableValue("visibleColumns") || name == tableValue("hiddenCount"))) {
        TableConfig const* const config =
            element.rowsTable != nullptr ? &element.rowsTable->config
            // NOLINTBEGIN(readability-avoid-nested-conditional-operator): a flat pick through the element's table kinds in the order they are wired
            : element.modelTable != nullptr ? &element.modelTable->config
            : element.gridTable != nullptr  ? &element.gridTable->config
                                            : nullptr;
        // NOLINTEND(readability-avoid-nested-conditional-operator)
        return config == nullptr ? Value{} : layoutElementValue(*config, name);
    }
    if (kind == "table" && name == tableValue("filters")) {
        TableConfig const* const config =
            element.rowsTable != nullptr ? &element.rowsTable->config
            // NOLINTBEGIN(readability-avoid-nested-conditional-operator): a flat pick through the element's table kinds in the order they are wired
            : element.modelTable != nullptr ? &element.modelTable->config
            : element.gridTable != nullptr  ? &element.gridTable->config
                                            : nullptr;
        // NOLINTEND(readability-avoid-nested-conditional-operator)
        return config == nullptr || !config->filters ? Value{} : filtersValueOf(config->filters());
    }
    if (kind == "table" && element.gridTable != nullptr) {
        FormGrid const& grid = element.gridTable->grid;
        FixedGridSource const* const fixed = element.gridTable->fixed.get();
        if (name == tableValue("modifiedCount")) {
            std::size_t const cells = fixed != nullptr ? fixed->modifiedCount() : grid.source->modifiedCount();
            return Value{static_cast<std::int64_t>(cells)};
        }
        if (name == tableValue("modifiedRows")) {
            std::size_t const cells = fixed != nullptr ? fixed->modifiedRows() : grid.source->modifiedRows();
            return Value{static_cast<std::int64_t>(cells)};
        }
        if (name == tableValue("errorCount")) {
            std::size_t const cells = fixed != nullptr ? fixed->errorCount() : grid.source->errorCount();
            return Value{static_cast<std::int64_t>(cells)};
        }
        if (name == tableValue("editing")) {
            std::optional<CellRef> const cell = grid.grid->editing();
            if (!cell) {
                return Value{};
            }
            return Value{ValueRecord{{"key", valueOfKey(cell->key)}, {"column", Value{cell->column}}}};
        }
        if (name == tableValue("selection")) {
            return cellRangeValue(grid.grid->selection());
        }
    }
    if (kind == "table" && (name == tableValue("modifiedCount") || name == tableValue("modifiedRows") ||
                            name == tableValue("errorCount"))) {
        return Value{std::int64_t{0}};
    }
    if (kind == "table" && name == tableValue("busyCount")) {
        if (element.modelTable == nullptr || element.modelTable->rows == nullptr) {
            return Value{std::int64_t{0}};
        }
        static_cast<void>(element.modelTable->marksRevision.get());
        return Value{element.modelTable->rows->states().busyCount()};
    }
    if (kind == "table" && (name == tableValue("selectionSet") || name == tableValue("selectedCount") ||
                            name == tableValue("selectedCountKind"))) {
        TableSelection const selection = selectionNow(element);
        if (name == tableValue("selectionSet")) {
            auto const json = parseJson(selectionJsonOf(selection));
            auto read = json ? valueFromJson(*json) : std::expected<Value, std::string>{Value{}};
            return read ? std::move(*read) : Value{};
        }
        SelectedCount counted{.rows = static_cast<std::int64_t>(selection.keys.size()), .kind = CountKind::Exact};
        if (element.modelTable != nullptr && element.modelTable->rows != nullptr) {
            static_cast<void>(element.modelTable->version.get());
            counted = element.modelTable->rows->selectedCount(selection);
        }
        if (name == tableValue("selectedCount")) {
            return Value{counted.rows};
        }
        return Value{std::string{counted.kind == CountKind::Exact ? "exact" : "approximate"}};
    }
    if (kind == "table" && element.modelTable != nullptr && element.modelTable->window != nullptr) {
        if (std::optional<Value> value = modelTableValue(*element.modelTable, name)) {
            return std::move(*value);
        }
    }
    if (kind == "table") {
        if (name == tableValue("selection")) {
            return tableSelection(element);
        }
        if (name == tableValue("activeKey")) {
            return element.activeKey.get();
        }
        if (name == tableValue("selectedCount")) {
            return count(tableSelection(element));
        }
        if (name == tableValue("sort")) {
            return tableSort(element);
        }
        if (name == tableValue("viewCount") || name == tableValue("page") || name == tableValue("pageCount") ||
            name == tableValue("pageFirst") || name == tableValue("pageLast")) {
            return tablePageValue(element, name);
        }
        if (name == tableValue("sourceCount")) {
            return element.rows == nullptr ? Value{std::int64_t{0}} : count(element.rows->get());
        }
        ExprPtr const rows = node.prop("rows");
        if ((name == tableValue("pending") || name == tableValue("error")) && rows && rows->kind == ExprKind::Query) {
            ScopeEnv const env{scope, nullptr};
            return env.control(name == tableValue("pending") ? ExprKind::Pending : ExprKind::Error, rows->name);
        }
        return name == tableValue("pending") ? Value{false} : Value{};
    }
    if (kind == "tabs") {
        // The shown tab's id: the bound one, else the user's own pick, else the first tab's.
        ExprPtr const selected = node.prop("selected");
        if (name != "selected") {
            return Value{};
        }
        if (selected && (selected->kind != ExprKind::Literal || !selected->literal.isNull())) {
            return evalIn(scope, nullptr, selected);
        }
        if (Value picked = element.draft.get(); !picked.isNull()) {
            return picked;
        }
        auto const tabs = node.partList("tabs");
        return tabs.empty() || tabs.front()->id.empty() ? Value{} : Value{tabs.front()->id};
    }
    if (kind == "form") {
        return formValue(element, name);
    }
    if (name == "draft") {
        return element.draft.get();
    }
    if (name == "dirty") {
        bool const unreadable = element.unreadable.get();
        return element.edited.get() || unreadable;
    }
    if (name == "focused") {
        return element.focused.get();
    }
    if (name == "touched") {
        return element.touched.get();
    }
    if (name == "checked" || name == "selected") {
        return element.bound != nullptr ? element.bound->get() : element.draft.get();
    }
    if (name == "selectedOption") {
        Value const selected = elementValue(element, "selected");
        ValueList const* const options = element.rows == nullptr ? nullptr : element.rows->get().asList();
        if (element.node->flag("multiple")) {
            // The options of the chosen keys, in the order chosen; a key without one is left out.
            ValueList chosen;
            ValueList const* const keys = selected.asList();
            for (std::size_t at = 0; options != nullptr && keys != nullptr && at < keys->size(); ++at) {
                auto const option =
                    std::ranges::find_if(*options, [&](Value const& each) { return optionKey(each) == keys->at(at); });
                if (option != options->end()) {
                    chosen.push_back(*option);
                }
            }
            return Value{std::move(chosen)};
        }
        if (options != nullptr && !selected.isNull()) {
            for (Value const& option : *options) {
                if (optionKey(option) == selected) {
                    return option;
                }
            }
        }
        return Value{};
    }
    if (name == "value") {
        if (element.bound != nullptr) {
            return element.bound->get();
        }
        return element.committed.get();
    }
    return Value{};
}

bool ScreenCore::touchedWithin(ElementState const& element) {
    if (element.node->kind != "group") {
        return false;
    }
    std::string const inside = element.node->path + "/";
    // Each scope with whether all of it is inside the group: what a component's fallback or a part holds is, though it
    // is written elsewhere in the document.
    std::vector<std::pair<RtScope const*, bool>> pending{{element.scope, false}};
    while (!pending.empty()) {
        auto const [scope, whole] = pending.back();
        pending.pop_back();
        static_cast<void>(scope->shape.get());
        if (std::ranges::any_of(scope->elements, [&inside, whole](std::unique_ptr<ElementState> const& other) {
                return (whole || other->node->path.starts_with(inside)) && other->touched.get();
            })) {
            return true;
        }
        // A switch's case, a row, a component and a part inside the group have scopes of their own; an overlay is its
        // own.
        for (RtScope const* const child : scope->children) {
            if (child->owner == nullptr && child->holder != nullptr &&
                (scope != element.scope || child->holder->path.starts_with(inside))) {
                pending.emplace_back(child, whole || child->contentOf != nullptr);
            }
        }
    }
    return false;
}

// --- Commands --------------------------------------------------------------------------------------------------

// NOLINTBEGIN(misc-no-recursion): command lists nest
void ScreenCore::runList(Commands const& commands, CommandCtx const& ctx, Done done) {
    if (!done) {
        done = [](bool) {};
    }
    if (commands.empty()) {
        done(true);
        return;
    }
    struct Join {
        std::size_t left = 0;
        bool ok = true;
        Done done;
    };
    if (recording) {
        logList(commands);
    }
    auto const join = std::make_shared<Join>(Join{.left = commands.size() + 1, .ok = true, .done = std::move(done)});
    auto const finish = [join](bool succeeded) {
        join->ok = join->ok && succeeded;
        if (--join->left == 0) {
            join->done(join->ok);
        }
    };
    for (Command const& command : commands) {
        runOne(command, ctx, finish);
    }
    finish(true);
}

// A command of the same batch may show or enable the target, which the widgets follow in the flush the batch ends
// with. The flush is posted when the batch ends, so a task posted from a task posted now runs behind it.
void ScreenCore::focusAfterFlush(Command const& command, CommandCtx const& ctx, bool found, Done const& done) {
    auto const again = [this, command = &command, weak = std::weak_ptr<RtScope>{ctx.scope}, bindings = ctx.bindings,
                        found, done, alive = std::weak_ptr<bool>{_alive}] {
        if (alive.expired()) {
            return;
        }
        std::shared_ptr<RtScope> const scope = weak.lock();
        bool const focused = scope != nullptr && focusTarget(*command, *scope, bindings.get());
        if (found) {
            return;
        }
        if (!focused) {
            report(command->path, "`" + command->target + "` is not mounted");
        }
        done(focused);
    };
    reactive::Runtime& owner = runtime();
    owner.owner().post([&owner, again, alive = std::weak_ptr<bool>{_alive}] {
        if (!alive.expired()) {
            owner.owner().post(again);
        }
    });
    if (found) {
        done(true);
    }
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): one case per command of ui/1.
void ScreenCore::runOne(Command const& command, CommandCtx const& ctx, Done done) {
    if (!done) {
        done = [](bool) {};
    }
    RtScope const& scope = *ctx.scope;
    if (command.kind != CommandKind::Set) {
        // A form whose prefill an earlier `set` of this list changed holds its new values before it is read.
        for (RtScope const* at = &scope; at != nullptr; at = at->parent.get()) {
            for (auto const& element : at->elements) {
                if (element->followPrefill) {
                    runtime().untracked([&] { element->followPrefill(); });
                }
            }
        }
    }
    if (command.kind == CommandKind::Download || command.kind == CommandKind::SwitchBackend) {
        // The host answers these later, maybe with another person signed in: what follows was the last one's to do.
        done = [done = std::move(done), &owner = session, started = session.clearings()](bool succeeded) {
            done(succeeded && owner.clearings() == started);
        };
    }
    auto const eval = [&](ExprPtr const& expr) { return evalIn(scope, ctx.bindings.get(), expr); };
    auto const finish = [&done](bool succeeded) { done(succeeded); };
    switch (command.kind) {
        case CommandKind::Set:
            runSet(command, ctx, done);
            return;
        case CommandKind::Reset:
            runReset(command, ctx, done);
            return;
        case CommandKind::Run:
            runMutation(command, ctx, std::move(done));
            return;
        case CommandKind::Refetch: {
            // A loaded document's `refetch` names a query in scope (`loadDocument` checks it), as `run` names a
            // mutation and `open` a dialog.
            scope.find(command.target)->query->refetch();
            finish(true);
            return;
        }
        case CommandKind::Open:
        case CommandKind::Close: {
            ElementState* target = nullptr;
            if (command.kind == CommandKind::Close && command.target == "self") {
                // `self` is the innermost dialog or drawer whose content holds the command, found lexically: the walk
                // stops at a component's fallback and at a part, which may stand in any dialog or in none.
                RtScope const* walk = &scope;
                while (walk->owner == nullptr && walk->contentOf == nullptr && walk->parent) {
                    walk = walk->parent.get();
                }
                target = walk->owner;
                if (target == nullptr && walk != rootScope.lock().get()) {
                    report(command.path, walk->parent == nullptr
                                             ? "`close: self` inside a component names no dialog or drawer"
                                             : "`close: self` inside a part names no dialog or drawer of the part");
                    finish(false);
                    return;
                }
                if (target == nullptr) {
                    finish((host != nullptr && host->closeInstance(this, _doc->id, std::nullopt)) ||
                           unsupported(command, "`close: self`"));
                    return;
                }
            } else {
                target = elementOf(command, scope);
                if (target == nullptr) {
                    finish(false);
                    return;
                }
            }
            ElementState& element = *target;
            if (element.node->prop("open")) {
                report(command.path, "the dialog's `open` is bound to an expression");
                finish(false);
                return;
            }
            bool const opening = command.kind == CommandKind::Open;
            if (opening && !element.open.peek()) {
                element.submitted.set(false);
                element.openings.set(element.openings.peek() + 1);
            }
            session.noteWrite();
            element.open.set(opening);
            finish(true);
            return;
        }
        case CommandKind::Navigate: {
            NavigateRequest const request{
                .screen = command.target,
                .route = eval(command.extra),
                .params = eval(command.value),
                .as = command.option,
                .call = false,
            };
            if (host == nullptr) {
                finish(unsupported(command, "`navigate`"));
                return;
            }
            // A navigation without `onResult` and `onCancel` asks for no answer, so it files no call: the screen it
            // opens answers nobody, and its `return` is the application's.
            if (command.commands.empty() && command.alternative.empty()) {
                finish(host->navigate(request, {}, {}) || unsupported(command, "`navigate`"));
                return;
            }
            std::weak_ptr<RtScope> const weak = ctx.scope;
            CommandCtx const kept = detached(ctx);
            // A screen that answers after another person signed in answers the person who left.
            auto const same = [this, started = session.clearings()] { return session.clearings() == started; };
            auto onResult = [this, weak, kept, same, list = &command.commands](Value const& result) {
                if (auto const held = weak.lock(); held && same()) {
                    auto const bindings = std::make_shared<Bindings>(*kept.bindings);
                    bindings->push_back(Binding{.name = "event", .read = [result] { return result; }});
                    CommandCtx const next{
                        .scope = held,
                        .bindings = bindings,
                        .cancelClose = kept.cancelClose,
                        .boundary = kept.boundary,
                    };
                    runtime().batch([&] { runList(*list, next, {}); });
                }
            };
            auto onCancel = [this, weak, kept, same, list = &command.alternative] {
                if (auto const held = weak.lock(); held && same()) {
                    CommandCtx next = kept;
                    next.scope = held;
                    runtime().batch([&] { runList(*list, next, {}); });
                }
            };
            finish(host->navigate(request, std::move(onResult), std::move(onCancel)) ||
                   unsupported(command, "`navigate`"));
            return;
        }
        case CommandKind::Return:
            finish(host != nullptr && host->closeInstance(this, _doc->id, eval(command.value))
                       ? true
                       : unsupported(command, "`return`"));
            return;
        case CommandKind::Focus:
            focusAfterFlush(command, ctx, focusTarget(command, scope, ctx.bindings.get()), done);
            return;
        case CommandKind::Host:
            runHostCommand(command, ctx, done);
            return;
        case CommandKind::SwitchBackend: {
            std::weak_ptr<RtScope> const weak = ctx.scope;
            // A committed switch is the session's, not the screen's: it is announced to every open screen even when
            // the one that asked has closed. The asking scope decides only whether its own commands go on.
            auto committed = [this, weak, owner = &session, lifetime = session.lifetime(), target = command.target,
                              path = command.path, done](std::expected<void, std::string> const& outcome) {
                if (outcome && !lifetime.expired()) {
                    owner->backendChanged(target);
                }
                if (!weak.lock()) {
                    return;
                }
                if (!outcome) {
                    report(path, "backendSwitchFailed: " + outcome.error());
                    done(false);
                    return;
                }
                done(true);
            };
            if (host != nullptr && host->switchBackend(command.target, std::move(committed))) {
                return;
            }
            report(command.path, "backend `" + command.target + "` is not listed");
            finish(false);
            return;
        }
        case CommandKind::ResetPrefs: {
            ValueRecord prefsNow = prefs.peek();
            if (command.target == "all") {
                prefsNow = prefDefaults;
            } else if (auto const found = prefDefaults.find(command.target); found != prefDefaults.end()) {
                prefsNow.insert_or_assign(command.target, found->second);
            }
            session.noteWrite();
            // A point that names a table is what the table's state says, so the table goes back too.
            for (auto const& [name, point] : _doc->customize) {
                if (command.target == "all" || command.target == name) {
                    auto const given = prefDefaults.find(name);
                    bool const none = given == prefDefaults.end() || given->second.isNull();
                    Value back;
                    if (!none) {
                        back = given->second;
                    } else if (point.kind == "columns") {
                        back = Value{ValueRecord{}};
                    }
                    static_cast<void>(tablePoint(point, back));
                }
            }
            prefs.set(std::move(prefsNow));
            if (host != nullptr) {
                host->resetPrefs(_doc->id, command.target);
            }
            finish(true);
            return;
        }
        case CommandKind::SetLocale:
            session.setLocale(command.target);
            if (host != nullptr) {
                host->setLocale(command.target);
            }
            finish(true);
            return;
        case CommandKind::SetContext: {
            // The shell checks the value against the switcher's options; with no switcher it is unsupported.
            Value const requested = eval(command.value);
            if (!session.requestContext(requested, finish)) {
                report(command.path,
                       "`setContext` was refused: " + std::string{session.can("context")
                                                                      ? "the value is not one of the scope's options"
                                                                      : "no scope switcher is declared"});
                finish(false);
            }
            return;
        }
        case CommandKind::Notify: {
            std::string const text = textOf(eval(command.value), ctx.scope->formatting());
            finish(host != nullptr && host->notify(text, command.option) ? true : unsupported(command, "`notify`"));
            return;
        }
        case CommandKind::Seq: {
            // A step that waits for a reply keeps the rest of the sequence in that reply's handler, which the
            // dispatcher may hold past the screen: the sequence holds its scope weakly and stops once it is gone.
            CommandCtx const inner = detached(CommandCtx{
                .scope = nullptr,
                .bindings = std::make_shared<Bindings>(*ctx.bindings),
                .cancelClose = ctx.cancelClose,
                .boundary = ctx.boundary,
            });
            std::weak_ptr<RtScope> const weak = ctx.scope;
            auto const step = std::make_shared<std::function<void(std::size_t)>>();
            *step = [this, inner, weak, list = &command.commands, done = std::move(done),
                     weakStep = std::weak_ptr<std::function<void(std::size_t)>>{step}](std::size_t index) {
                auto const held = weak.lock();
                if (index == list->size() || !held) {
                    done(held != nullptr);
                    return;
                }
                auto const self = weakStep.lock();
                CommandCtx current = inner;
                current.scope = held;
                runOne(list->at(index), current, [self, index, done](bool succeeded) {
                    if (!succeeded) {
                        done(false);
                        return;
                    }
                    (*self)(index + 1);
                });
            };
            (*step)(0);
            return;
        }
        case CommandKind::All: {
            CommandCtx const inner{
                .scope = ctx.scope,
                .bindings = std::make_shared<Bindings>(*ctx.bindings),
                .cancelClose = ctx.cancelClose,
                .boundary = ctx.boundary,
            };
            runList(command.commands, inner, std::move(done));
            return;
        }
        case CommandKind::If: {
            Value const condition = eval(command.value);
            bool const* const flag = condition.asBool();
            if (flag == nullptr) {
                finish(true);
                return;
            }
            runList(*flag ? command.commands : command.alternative, ctx, std::move(done));
            return;
        }
        case CommandKind::CancelClose:
            *ctx.cancelClose = true;
            finish(true);
            return;
        case CommandKind::Retry:
            // `retry` is valid only inside a boundary's `error`, whose scopes keep their boundary.
            if (BoundaryRuntime const* const boundary = boundaryOf(ctx)) {
                for (QueryRuntime* const query : boundary->queries) {
                    if (!runtime().untracked([&] { return query->error(); }).isNull()) {
                        query->refetch();
                    }
                }
            }
            finish(true);
            return;
        case CommandKind::SignIn: {
            NameRef const* const found = scope.find(command.target);
            Value const reply = found != nullptr && found->category == NameCategory::Mutation
                                    ? runtime().untracked([&] { return found->mutation->result(); })
                                    : Value{};
            session.clear();
            if (host != nullptr && host->signIn(reply)) {
                finish(true);
                return;
            }
            // Nobody signed in, so this screen stays and shows what it showed.
            session.fetchMounted();
            finish(unsupported(command, "`signIn`"));
            return;
        }
        case CommandKind::SignOut:
            session.clear();
            if (host != nullptr) {
                host->signOut();
            }
            finish(true);
            return;
        case CommandKind::Upload:
        case CommandKind::Download:
        default:
            runTransfer(command, ctx, std::move(done));
            return;
    }
}

ElementState* ScreenCore::elementOf(Command const& command, RtScope const& scope) {
    if (NameRef const* const found = scope.find(command.target); found != nullptr && found->element != nullptr) {
        return found->element;
    }
    for (RtScope const* at = &scope; at != nullptr; at = at->parent.get()) {
        if (at->rowElement) {
            if (ElementState* const element = at->rowElement(command.target)) {
                return element;
            }
        }
    }
    report(command.path, "`" + command.target + "` is not shown here");
    return nullptr;
}

BoundaryRuntime* ScreenCore::boundaryOf(CommandCtx const& ctx) {
    if (ctx.boundary) {
        return ctx.boundary.get();
    }
    for (RtScope const* at = ctx.scope.get(); at != nullptr; at = at->parent.get()) {
        if (at->boundary) {
            return at->boundary.get();
        }
    }
    return nullptr;
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): a single run, or a run per list item.
void ScreenCore::runMutation(Command const& command, CommandCtx const& ctx, Done done) const {
    RtScope const& scope = *ctx.scope;
    MutationRuntime& mutation = *scope.find(command.target)->mutation;
    RtScope const& policy = scope.policyScope();
    if (policy.submitted != nullptr) {
        policy.submitted->set(true);
    }
    if (policy.owner != nullptr && !runtime().untracked([&] { return policy.ready(); })) {
        done(false);
        return;
    }
    auto const bodyFor = [&](Bindings const& bindings) {
        return command.value ? evalIn(scope, &bindings, command.value) : mutation.declaredBody(bindings);
    };
    if (!command.extra) {
        Value body = bodyFor(*ctx.bindings);
        mutation.run(std::move(body), std::make_shared<Bindings const>(*ctx.bindings),
                     [bindings = ctx.bindings, bindAs = command.binding, done = std::move(done)](bool succeeded,
                                                                                                 Value const& reply) {
                         if (succeeded && !bindAs.empty()) {
                             bindings->push_back(Binding{.name = bindAs, .read = [reply] { return reply; }});
                         }
                         done(succeeded);
                     });
        return;
    }
    Value const each = evalIn(scope, ctx.bindings.get(), command.extra);
    ValueList const items = each.asList() == nullptr ? ValueList{} : *each.asList();
    if (items.empty()) {
        done(true);
        return;
    }
    struct Each {
        std::size_t left = 0;
        bool ok = true;
        Done done;
        std::shared_ptr<QueryHold> hold;
    };
    auto const state =
        std::make_shared<Each>(Each{.left = items.size(), .ok = true, .done = std::move(done), .hold = nullptr});
    std::vector<Value> bodies;
    std::vector<std::shared_ptr<Bindings const>> bound;
    for (Value const& item : items) {
        Bindings bindings = *ctx.bindings;
        if (!command.binding.empty()) {
            bindings.push_back(Binding{.name = command.binding, .read = [item] { return item; }});
        }
        bodies.push_back(bodyFor(bindings));
        bound.push_back(std::make_shared<Bindings const>(std::move(bindings)));
    }
    // Every element goes to the instance the bodies were made for, whatever the alias names by its turn.
    RunTarget const target = mutation.target();
    if (mutation.decl().concurrency != Concurrency::Exclusive) {
        for (std::size_t index = 0; index < bodies.size(); ++index) {
            mutation.run(
                bodies.at(index), bound.at(index),
                [state](bool succeeded, Value const&) {
                    state->ok = state->ok && succeeded;
                    if (--state->left == 0) {
                        state->done(state->ok);
                    }
                },
                target);
        }
        return;
    }
    // An exclusive mutation refuses a run while another is in flight, so its elements go one after another. Those
    // still to come hold the instance's reads back, as runs that wait in a queue do.
    state->hold = session.holdQueries(mutation.typeId(), target.token, mutation.decl().action);
    auto const step = std::make_shared<std::function<void(std::size_t)>>();
    *step = [&mutation, bodies, bound, state, target,
             weakStep = std::weak_ptr<std::function<void(std::size_t)>>{step}](std::size_t index) {
        if (index == bodies.size()) {
            endHold(state->hold);
            state->done(state->ok);
            return;
        }
        auto const self = weakStep.lock();
        mutation.run(
            bodies.at(index), bound.at(index),
            [self, state, index](bool succeeded, Value const&) {
                if (!succeeded) {
                    endHold(state->hold);
                    state->done(false);
                    return;
                }
                (*self)(index + 1);
            },
            target);
    };
    (*step)(0);
}

// NOLINTEND(misc-no-recursion)
void ScreenCore::writeSlot(StateSlot& slot, std::span<std::string const> within, Value value, Command const& command,
                           Done const& done) {
    slot.scope->core.initState(*slot.scope, slot);
    Type const& type = slot.decl->type;
    std::optional<Value> next = admittedWrite(type, slot.value->peek(), within, std::move(value));
    if (!next) {
        report(command.path, "`set` writes a value that is not a " + type.name());
        done(false);
        return;
    }
    session.noteWrite();
    slot.value->set(*std::move(next));
    done(true);
}

void ScreenCore::runSetApp(Command const& command, std::span<std::string const> rest, Value value, Done const& done) {
    if (RtScope const* const app = session.appScope(); app != nullptr && !rest.empty()) {
        NameRef const* const named = app->find(rest.front());
        if (named != nullptr && named->category == NameCategory::State) {
            writeSlot(*named->state, rest.subspan(1), std::move(value), command, done);
            return;
        }
        report(command.path, "`app." + rest.front() + "` is not state of the app document");
        done(false);
        return;
    }
    std::string name;
    for (std::string const& segment : rest) {
        name += name.empty() ? segment : "." + segment;
    }
    done(host != nullptr && host->setAppValue(name, value) ? true : unsupported(command, "`set` of `app`"));
}

void ScreenCore::runSet(Command const& command, CommandCtx const& ctx, Done const& done) {
    RtScope const& scope = *ctx.scope;
    auto path = splitPath(command.target);
    if (!path || path->empty()) {
        done(false);
        return;
    }
    std::string const head = path->front();
    std::span<std::string const> const rest = std::span<std::string const>{*path}.subspan(1);
    Value value = evalIn(scope, ctx.bindings.get(), command.value);
    if (head == "app") {
        runSetApp(command, rest, std::move(value), done);
        return;
    }
    NameRef const* const found = scope.find(head);
    if (found != nullptr && found->category == NameCategory::State) {
        writeSlot(*found->state, rest, std::move(value), command, done);
        return;
    }
    if (found != nullptr && found->category == NameCategory::Element) {
        ElementState& element = *found->element;
        session.noteWrite();
        element.draft.set(value);
        // What the application put there is not the user's: a bound input follows its value from here on.
        element.edited.set(false);
        element.unreadable.set(false);
        if (element.bound == nullptr) {
            element.committed.set(std::move(value));
        }
        done(true);
        return;
    }
    report(command.path, "`set` names nothing writable here");
    done(false);
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): resolves the target, then resets its elements and every scope of its content in one pass
void ScreenCore::runReset(Command const& command, CommandCtx const& ctx, Done const& done) {
    RtScope const& scope = *ctx.scope;
    NameRef const* const found = scope.find(command.target);
    auto const resetScope = [this](RtScope const& owner) {
        resetStates(owner);
        for (auto const& element : owner.elements) {
            element->draft.set(element->bound != nullptr ? runtime().untracked([&] { return element->bound->get(); })
                                                         : uncontrolledDraft(*element->node));
            element->committed.set(Value{});
            element->edited.set(false);
            element->unreadable.set(false);
            element->touched.set(false);
            element->submitted.set(false);
            element->activeKey.set(Value{});
            if (element->bound == nullptr) {
                element->selection.set(Value{ValueList{}});
                if (element->modelTable != nullptr) {
                    element->modelTable->viewSelection.set(std::nullopt);
                }
            }
            if (element->reload) {
                runtime().untracked([&] { element->reload(); });
            } else if (element->form != nullptr) {
                (*element->form).reset();
            }
            if (element->collection != nullptr) {
                element->collection->close();
            }
            if (element->wizard != nullptr) {
                element->wizard->restart();
            }
        }
    };
    bool known = true;
    session.noteWrite();
    if (found != nullptr && found->category == NameCategory::State) {
        StateSlot& slot = *found->state;
        initState(*slot.scope, slot);
        slot.value->set(runtime().untracked([&] { return evalIn(*slot.scope, nullptr, slot.decl->init); }));
    } else if (found != nullptr && found->category == NameCategory::Element) {
        ElementState& element = *found->element;
        element.submitted.set(false);
        if (RtScope* const inner = element.inner.peek()) {
            // The content is the dialog's scope and every scope nested in it: a switch case, a row, a nested
            // overlay. They are listed before any is reset, and held weakly, since a reset state can unmount a case.
            std::vector<std::weak_ptr<RtScope>> content;
            std::vector<RtScope*> pending{inner};
            while (!pending.empty()) {
                RtScope* const next = pending.back();
                pending.pop_back();
                content.push_back(next->weak_from_this());
                pending.insert(pending.end(), next->children.rbegin(), next->children.rend());
            }
            for (std::weak_ptr<RtScope> const& held : content) {
                if (std::shared_ptr<RtScope> const nested = held.lock()) {
                    resetScope(*nested);
                }
            }
        }
    } else {
        report(command.path, "`reset` names no state or dialog here");
        known = false;
    }
    done(known);
}

void ScreenCore::runHostCommand(Command const& command, CommandCtx const& ctx, Done const& done) {
    // A command limited to other documents is one this document cannot see: missing, and nothing runs.
    if (!session.hostNameIn(HostNameKind::Command, command.target, doc().id)) {
        report(command.path, "host command `" + command.target + "` is missing");
        done(false);
        return;
    }
    Value const args = evalIn(*ctx.scope, ctx.bindings.get(), command.value);
    if (auto const& run = session.hostCommandRunner()) {
        HostCommandResult const result = run(command.target, args);
        if (result.kind == HostCommandResult::Kind::Missing) {
            report(command.path, "host command `" + command.target + "` is missing");
        } else if (result.kind == HostCommandResult::Kind::Refused) {
            report(command.path, result.reason);
        }
        done(result.kind == HostCommandResult::Kind::Ran);
        return;
    }
    bool const known = host != nullptr && host->hostCommand(command.target, args);
    if (!known) {
        report(command.path, "host command `" + command.target + "` is missing");
    }
    done(known);
}

}  // namespace morph::ui::detail
