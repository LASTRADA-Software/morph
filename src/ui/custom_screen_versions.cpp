// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <expected>
#include <glaze/glaze.hpp>
#include <map>
#include <morph/core/wire.hpp>
#include <morph/forms/version.hpp>
#include <morph/ui/custom_screen_versions.hpp>
#include <morph/ui/document.hpp>
#include <morph/ui/json_patch.hpp>
#include <morph/ui/value.hpp>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

namespace morph::ui {

namespace {

using forms::FieldVersion;

/// @brief A refusal of the whole input, or at @p path.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): where, then why, as a `Refusal` reads.
[[nodiscard]] std::unexpected<Refusal> refusedAt(std::string path, std::string reason) {
    return std::unexpected(Refusal{.document = {}, .path = std::move(path), .reason = std::move(reason)});
}

/// @brief One element of a document: a node or a part with an id, other than a form's field overlay (whose id is the
///        field's name).
struct Element {
    std::string id;
    std::string path;
    std::string since;
    /// The key of the nearest element holding it, and that element's path; both empty for the document itself.
    std::string parent;
    std::string parentPath;
    /// The part it is in; empty for one of the screen's view or head.
    std::string part;

    /// What names it in the document: its id, and in a part the part's name before it, since two parts may use one id.
    [[nodiscard]] std::string key() const { return part.empty() ? id : part + ":" + id; }
};

/// @brief One `form` node: its id, the action it binds, where it is, and the fields its overlays name.
struct Form {
    std::string id;
    std::string action;
    std::string path;
    std::map<std::string, std::string, std::less<>> overlays;  // field name to the overlay's path

    [[nodiscard]] std::string key() const { return id.empty() ? action : id; }
};

/// @brief What a document's walk finds, in document order.
struct Walked {
    std::vector<Element> elements;
    std::vector<Form> forms;
    /// The first element of each key; an id used in more than one scope is found by its first.
    std::map<std::string, std::size_t, std::less<>> byKey;
    /// Every id, in whichever part.
    std::set<std::string, std::less<>> ids;
    /// The parts' names.
    std::set<std::string, std::less<>> parts;

    /// Whether the document has @p element of another: under the same key, or anywhere for one that is in no part or
    /// in a part this document has not, since an element can move into a part or out of one.
    [[nodiscard]] bool has(Element const& element) const {
        bool const samePart = !element.part.empty() && parts.contains(element.part);
        return byKey.contains(element.key()) || (!samePart && ids.contains(element.id));
    }
};

// NOLINTBEGIN(misc-no-recursion): a document is a tree of nodes, and the walk descends it.
void walkNode(DocNode const& node, Element const& holder, Walked& walked) {
    Element inner = holder;
    if (node.kind == "form") {
        Form form{.id = node.id, .action = std::string{node.name("action")}, .path = node.path, .overlays = {}};
        for (DocNodePtr const& record : node.partList("fields")) {
            for (DocNodePtr const& overlay : record->partList("fields")) {
                form.overlays.emplace(overlay->id, overlay->path);
            }
        }
        walked.forms.push_back(std::move(form));
    }
    if (node.kind != "field" && !node.id.empty()) {
        Element element{.id = node.id,
                        .path = node.path,
                        .since = node.since,
                        .parent = holder.id.empty() ? std::string{} : holder.key(),
                        .parentPath = holder.path,
                        .part = holder.part};
        walked.byKey.try_emplace(element.key(), walked.elements.size());
        walked.ids.insert(node.id);
        inner = Element{
            .id = node.id, .path = node.path, .since = {}, .parent = {}, .parentPath = {}, .part = holder.part};
        walked.elements.push_back(std::move(element));
    }
    for (auto const& [key, nodes] : node.children) {
        for (DocNodePtr const& child : nodes) {
            walkNode(*child, inner, walked);
        }
    }
    for (auto const& [key, parts] : node.parts) {
        for (DocNodePtr const& part : parts) {
            walkNode(*part, inner, walked);
        }
    }
}
// NOLINTEND(misc-no-recursion)

/// @brief The elements and forms of a document: its head's parts, its view and its parts, each once. A component's
///        fallback is a scope of its own that nothing outside it names, so it is not walked.
[[nodiscard]] Walked walk(Document const& document) {
    Walked walked;
    Element const top{};
    for (auto const* const list : {&document.status, &document.actions, &document.menu, &document.tools}) {
        for (DocNodePtr const& part : *list) {
            walkNode(*part, top, walked);
        }
    }
    if (document.view != nullptr) {
        walkNode(*document.view, top, walked);
    }
    for (auto const& [name, part] : document.parts) {
        walked.parts.insert(name);
        Element const holder{.id = {}, .path = {}, .since = {}, .parent = {}, .parentPath = {}, .part = name};
        walkNode(*part.view, holder, walked);
    }
    return walked;
}

/// @brief The value at @p pointer in @p json, or null.
[[nodiscard]] Json* resolve(Json& json, std::string_view pointer) {
    auto const tokens = pointerTokens(pointer);
    if (!tokens) {
        return nullptr;
    }
    Json* current = &json;
    for (std::string const& token : *tokens) {
        if (auto* const object = std::get_if<Json::object_t>(&current->data)) {
            auto* const found = object->find(token);
            if (found == object->end()) {
                return nullptr;
            }
            current = &found->second;
        } else if (auto* const array = std::get_if<Json::array_t>(&current->data)) {
            std::size_t position = 0;
            char const* const last = std::to_address(token.end());
            auto const [end, error] = std::from_chars(std::to_address(token.begin()), last, position);
            if (error != std::errc{} || end != last || position >= array->size()) {
                return nullptr;
            }
            current = &array->at(position);
        } else {
            return nullptr;
        }
    }
    return current;
}

/// @brief A document's text, loaded as a save loads it apart from the catalog, and parsed.
struct Loaded {
    Document document;
    Json json;
};

[[nodiscard]] std::expected<Loaded, Refusal> load(std::string_view text) {
    auto json = parseJson(text);
    if (!json) {
        return refusedAt("", std::move(json.error()));
    }
    auto document = loadDocument(*json, LoadOptions{.chartTypes = ChartTypes::Any});
    if (!document) {
        return std::unexpected(std::move(document.error()));
    }
    return Loaded{.document = std::move(*document), .json = std::move(*json)};
}

/// @brief The `knownVersion` of a loaded document; the first version when it has none. The loader checked it.
[[nodiscard]] FieldVersion knownVersionOf(Json const& json) {
    auto const* const object = std::get_if<Json::object_t>(&json.data);
    Json::object_t::const_iterator const found = object->find(kKnownVersionKey);
    if (found == object->end()) {
        return FieldVersion{};
    }
    return forms::parseSince(std::get<std::string>(found->second.data)).value_or(FieldVersion{});
}

/// @brief One field of an action's schema, with its `x-since`.
struct SchemaField {
    std::string name;
    std::string since;
    FieldVersion version;
};

/// @brief The fields of the action a form binds, or nothing when @p schemas does not know it.
[[nodiscard]] std::expected<std::optional<std::vector<SchemaField>>, Refusal> schemaFields(
    ActionSchemaLookup const& schemas, Form const& form) {
    std::optional<std::string> const text = schemas ? schemas(form.action) : std::nullopt;
    if (!text) {
        return std::nullopt;
    }
    auto const json = parseJson(*text);
    auto const* const object = json ? std::get_if<Json::object_t>(&json->data) : nullptr;
    if (object == nullptr) {
        return refusedAt(form.path, "the schema of `" + form.action + "` is not a JSON object");
    }
    std::vector<SchemaField> fields;
    Json::object_t::const_iterator const properties = object->find("properties");
    auto const* const members =
        properties == object->end() ? nullptr : std::get_if<Json::object_t>(&properties->second.data);
    if (members == nullptr) {
        return fields;
    }
    for (auto const& [name, property] : *members) {
        SchemaField field{.name = name, .since = {}, .version = {}};
        auto const* const node = std::get_if<Json::object_t>(&property.data);
        Json::object_t::const_iterator const since =
            node == nullptr ? Json::object_t::const_iterator{} : node->find("x-since");
        if (node != nullptr && since != node->end()) {
            auto const* const written = std::get_if<std::string>(&since->second.data);
            auto version = forms::parseSince(written == nullptr ? std::string_view{"?"} : *written);
            if (!version) {
                return refusedAt(form.path, "the schema of `" + form.action + "` gives `" + name +
                                                "` an `x-since` that is not a version: " + version.error());
            }
            field.since = *written;
            field.version = std::move(*version);
        }
        fields.push_back(std::move(field));
    }
    return fields;
}

/// @brief The highest `since` of @p walked's elements and of its forms' fields.
[[nodiscard]] std::expected<FieldVersion, Refusal> versionOf(Walked const& walked, ActionSchemaLookup const& schemas) {
    FieldVersion highest;
    for (Element const& element : walked.elements) {
        // The loader checked every `since`.
        FieldVersion version = forms::parseSince(element.since).value_or(FieldVersion{});
        if (version > highest) {
            highest = std::move(version);
        }
    }
    for (Form const& form : walked.forms) {
        auto fields = schemaFields(schemas, form);
        if (!fields) {
            return std::unexpected(std::move(fields.error()));
        }
        for (SchemaField const& field : fields->value_or(std::vector<SchemaField>{})) {
            if (field.version > highest) {
                highest = field.version;
            }
        }
    }
    return highest;
}

/// @brief The form of @p layout that stands for @p form of the base: the same id, or for a form without one the first
///        form of the same action.
[[nodiscard]] Form const* counterpart(Walked const& layout, Form const& form) {
    auto const found = std::ranges::find_if(layout.forms, [&form](Form const& candidate) {
        return form.id.empty() ? candidate.action == form.action : candidate.id == form.id;
    });
    return found == layout.forms.end() ? nullptr : &*found;
}

/// @brief Every form of @p layout that @p form of the base stands for: the one of its id, or for a form without one
///        each form of its action without one, and the first of the action when each has an id.
[[nodiscard]] std::vector<Form const*> counterparts(Walked const& layout, Form const& form) {
    std::vector<Form const*> found;
    if (form.id.empty()) {
        for (Form const& candidate : layout.forms) {
            if (candidate.id.empty() && candidate.action == form.action) {
                found.push_back(&candidate);
            }
        }
    }
    if (found.empty()) {
        if (Form const* const first = counterpart(layout, form)) {
            found.push_back(first);
        }
    }
    return found;
}

/// @brief Where @p element sits under its holder in @p json: the member's pointer from the holder and, when the
///        member is an array, the index.
[[nodiscard]] LayoutPlace placeOf(Element const& element, Json& json) {
    std::string const relative = element.path.substr(element.parentPath.size());
    LayoutPlace place{.parent = element.parent, .path = relative, .index = std::nullopt};
    auto const slash = relative.rfind('/');
    std::string const container = relative.substr(0, slash);
    Json const* const holder = resolve(json, element.parentPath + container);
    if (holder != nullptr && std::holds_alternative<Json::array_t>(holder->data)) {
        std::string_view const token = std::string_view{relative}.substr(slash + 1);
        std::size_t index = 0;
        std::from_chars(std::to_address(token.begin()), std::to_address(token.end()), index);
        place.path = container;
        place.index = index;
    }
    return place;
}

/// @brief The elements of the base that are added: newer than @p known, and absent from @p layout. An element held by
///        another added element comes with it and is not listed, nor is one in a part the copy has not, which comes
///        with the part's place. @p paths gets each one's place in the base, in the same order.
void addElements(Walked const& base, Json& baseJson, Walked const& layout, FieldVersion const& known,
                 std::vector<LayoutAddition>& added, std::vector<std::string>& paths) {
    // The places of the elements that come. What one holds comes with it, an element the copy has elsewhere too.
    std::set<std::string, std::less<>> coming;
    for (Element const& element : base.elements) {
        if (coming.contains(element.parentPath)) {
            coming.insert(element.path);
            continue;
        }
        if (!element.part.empty() && !layout.parts.contains(element.part)) {
            continue;
        }
        if (layout.has(element) || forms::parseSince(element.since).value_or(FieldVersion{}) <= known) {
            continue;
        }
        coming.insert(element.path);
        paths.push_back(element.path);
        added.push_back(LayoutAddition{.kind = LayoutItemKind::Element,
                                       .key = element.key(),
                                       .id = element.id,
                                       .since = element.since,
                                       .place = placeOf(element, baseJson),
                                       .form = {},
                                       .action = {}});
    }
}

/// @brief The changes, with the walks they were found by, for `applyLayoutChoices` to act on.
struct Compared {
    LayoutChanges changes;
    /// Every place in the copy each removal's key stands for: an id one element holds in each of several scopes, and
    /// a field two forms of one action without ids both overlay, are one removal at several places.
    std::map<std::string, std::vector<std::string>, std::less<>> removedPaths;
    /// Where each added element is in the base, in the order of `changes.added`, which lists the elements first: two
    /// elements of one id in two dialogs are two additions with one key.
    std::vector<std::string> addedPaths;
    Loaded base;
    Loaded layout;
    Walked baseWalk;
    Walked layoutWalk;
};

/// @brief The fields of base forms that are added: newer than the copy's version, on a form the copy has, with no
///        overlay there. `versionOf` read every base form's schema already, so none is refused here.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the base, then the copy, as everywhere here.
void addFields(Walked const& base, Walked const& layout, ActionSchemaLookup const& schemas, LayoutChanges& changes) {
    for (Form const& form : base.forms) {
        std::vector<Form const*> const mine = counterparts(layout, form);
        auto const fields = schemaFields(schemas, form);
        for (SchemaField const& field : fields->value_or(std::vector<SchemaField>{})) {
            std::string const key = form.key() + "/" + field.name;
            // Two forms of one action without ids are one key, listed once.
            if (field.version > changes.knownVersion &&
                std::ranges::any_of(mine, [&field](Form const* own) { return !own->overlays.contains(field.name); }) &&
                std::ranges::none_of(changes.added,
                                     [&key](LayoutAddition const& listed) { return listed.key == key; })) {
                changes.added.push_back(LayoutAddition{.kind = LayoutItemKind::Field,
                                                       .key = key,
                                                       .id = field.name,
                                                       .since = field.since,
                                                       .place = {},
                                                       .form = form.id,
                                                       .action = form.action});
            }
        }
    }
}

/// @brief What the copy refers to that the base lost: its elements with a `since` the base has no id for, then the
///        overlays of fields its forms' actions no longer have.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the base, then the copy, as everywhere here.
[[nodiscard]] std::optional<Refusal> addRemovals(Walked const& base, Walked const& layout,
                                                 ActionSchemaLookup const& schemas, LayoutChanges& changes,
                                                 std::map<std::string, std::vector<std::string>, std::less<>>& paths) {
    // Lists @p removal once per key, and notes @p path under its key.
    auto const note = [&changes, &paths](LayoutRemoval removal, std::string const& path) {
        auto [found, fresh] = paths.try_emplace(removal.key);
        found->second.push_back(path);
        if (fresh) {
            changes.removed.push_back(std::move(removal));
        }
    };
    for (Element const& element : layout.elements) {
        if (!element.since.empty() && !base.has(element)) {
            std::vector<std::string> holds;
            for (Element const& inside : layout.elements) {
                if (inside.path.starts_with(element.path + "/") && (inside.since.empty() || base.has(inside))) {
                    holds.push_back(inside.id);
                }
            }
            note(LayoutRemoval{.kind = LayoutItemKind::Element,
                               .key = element.key(),
                               .id = element.id,
                               .form = {},
                               .action = {},
                               .holds = std::move(holds)},
                 element.path);
        }
    }
    for (Form const& form : layout.forms) {
        auto fields = schemaFields(schemas, form);
        if (!fields) {
            return std::move(fields.error());
        }
        if (!fields->has_value()) {
            continue;
        }
        std::vector<SchemaField> const& properties = fields->value();
        for (auto const& [field, overlay] : form.overlays) {
            bool const known = std::ranges::any_of(
                properties, [&field](SchemaField const& candidate) { return candidate.name == field; });
            if (!known) {
                note(LayoutRemoval{.kind = LayoutItemKind::Field,
                                   .key = form.key() + "/" + field,
                                   .id = field,
                                   .form = form.id,
                                   .action = form.action},
                     overlay);
            }
        }
    }
    return std::nullopt;
}

[[nodiscard]] std::expected<Compared, Refusal> compare(std::string_view baseText, ActionSchemaLookup const& schemas,
                                                       std::string_view layoutText) {
    auto base = load(baseText);
    if (!base) {
        return std::unexpected(std::move(base.error()));
    }
    auto layout = load(layoutText);
    if (!layout) {
        return std::unexpected(std::move(layout.error()));
    }
    Compared compared{
        .changes = {}, .base = std::move(*base), .layout = std::move(*layout), .baseWalk = {}, .layoutWalk = {}};
    compared.baseWalk = walk(compared.base.document);
    compared.layoutWalk = walk(compared.layout.document);
    auto version = versionOf(compared.baseWalk, schemas);
    if (!version) {
        return std::unexpected(std::move(version.error()));
    }
    LayoutChanges& changes = compared.changes;
    changes.baseVersion = std::move(*version);
    changes.knownVersion = knownVersionOf(compared.layout.json);
    addElements(compared.baseWalk, compared.base.json, compared.layoutWalk, changes.knownVersion, changes.added,
                compared.addedPaths);
    addFields(compared.baseWalk, compared.layoutWalk, schemas, changes);
    if (auto refusal = addRemovals(compared.baseWalk, compared.layoutWalk, schemas, changes, compared.removedPaths)) {
        return std::unexpected(std::move(*refusal));
    }
    return compared;
}

/// @brief Orders JSON Pointers so that removing them in this order never moves one not yet removed: later array
///        indices and deeper members first.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): an ordering's two sides.
[[nodiscard]] bool removedBefore(std::string_view lhs, std::string_view rhs) {
    auto const tokens = [](std::string_view pointer) {
        std::vector<std::string_view> out;
        while (!pointer.empty()) {
            pointer.remove_prefix(1);
            auto const slash = pointer.find('/');
            out.push_back(pointer.substr(0, slash));
            pointer = slash == std::string_view::npos ? std::string_view{} : pointer.substr(slash);
        }
        return out;
    };
    auto const numeric = [](std::string_view token) {
        return !token.empty() && std::ranges::all_of(token, [](char chr) { return chr >= '0' && chr <= '9'; });
    };
    auto const left = tokens(lhs);
    auto const right = tokens(rhs);
    std::size_t const common = std::min(left.size(), right.size());
    for (std::size_t index = 0; index < common; ++index) {
        std::string_view const one = left.at(index);
        std::string_view const two = right.at(index);
        if (one == two) {
            continue;
        }
        if (numeric(one) && numeric(two) && one.size() != two.size()) {
            return one.size() > two.size();
        }
        return one > two;
    }
    return left.size() > right.size();
}

/// @brief One RFC 6902 operation.
[[nodiscard]] Json operation(std::string_view kind, std::string path, std::optional<Json> value = std::nullopt) {
    Json::object_t made{{"op", Json(std::string{kind})}, {"path", Json(std::move(path))}};
    if (value) {
        made.emplace("value", std::move(*value));
    }
    // Not braces: a braced `Json` is an array of what the braces hold.
    return Json(std::move(made));  // NOLINT(modernize-return-braced-init-list)
}

/// @brief @p json with @p operations applied, or the refusal naming the operation that does not apply.
[[nodiscard]] std::expected<Json, Refusal> patched(Json json, Json::array_t operations) {
    if (operations.empty()) {
        return json;
    }
    auto result = applyJsonPatch(std::move(json), Json(std::move(operations)));
    if (!result) {
        return refusedAt("", "the update does not apply to this custom screen: " + result.error());
    }
    return std::move(*result);
}

/// @brief @p json as text, with control bytes escaped inside the writer as the wire does: glaze's default leaves them
///        raw, which is invalid JSON.
[[nodiscard]] std::expected<std::string, Refusal> written(Json const& json) {
    auto text = glz::write<::morph::wire::detail::EscapingWriteOpts{}>(json);
    if (!text) {
        return refusedAt("", "the updated custom screen could not be written");
    }
    return std::move(*text);
}

/// @brief The removals and the left-out fields, on the copy as loaded: neither moves an element another names.
[[nodiscard]] std::expected<Json, Refusal> trimmed(Compared& compared, LayoutChoices const& choices) {
    Json::array_t operations;
    std::set<std::string, std::less<>> withFields;
    for (LayoutAddition const& addition : compared.changes.added) {
        auto const choice = choices.added.find(addition.key);
        if (addition.kind != LayoutItemKind::Field ||
            (choice != choices.added.end() && choice->second == AddedChoice::TakeOver)) {
            continue;
        }
        for (Form const* const form :
             counterparts(compared.layoutWalk,
                          Form{.id = addition.form, .action = addition.action, .path = {}, .overlays = {}})) {
            if (form->overlays.contains(addition.id)) {
                continue;
            }
            std::string const fields = pointerAppend(form->path, "fields");
            if (resolve(compared.layout.json, fields) == nullptr && !withFields.contains(fields)) {
                operations.push_back(operation("add", fields, Json(Json::object_t{})));
            }
            withFields.insert(fields);
            operations.push_back(
                operation("add", pointerAppend(fields, addition.id), Json(Json::object_t{{"omit", Json(true)}})));
        }
    }
    std::vector<std::string> removals;
    for (LayoutRemoval const& removal : compared.changes.removed) {
        auto const choice = choices.removed.find(removal.key);
        if (choice == choices.removed.end() || choice->second != RemovedChoice::Drop) {
            continue;
        }
        // Every place the key stands for, from the walk that found it: a lookup by id or by form would find only
        // the first.
        auto const places = compared.removedPaths.find(removal.key);
        if (places != compared.removedPaths.end()) {
            removals.insert(removals.end(), places->second.begin(), places->second.end());
        }
    }
    std::ranges::sort(removals, removedBefore);
    for (std::string& path : removals) {
        operations.push_back(operation("remove", std::move(path)));
    }
    return patched(std::move(compared.layout.json), std::move(operations));
}

/// The member that marks the holder of an addition while the choices are applied: no document has a key of this name.
constexpr std::string_view kHolderMark = "\x01holder";

/// @brief Marks in the copy's JSON each element an addition goes into, so it is found again whatever the choices
///        before it moved. The document between two choices need not load: one may name what the next one brings.
void markHolders(Compared& compared) {
    for (LayoutAddition const& addition : compared.changes.added) {
        auto const found = compared.layoutWalk.byKey.find(addition.place.parent);
        if (addition.place.parent.empty() || found == compared.layoutWalk.byKey.end()) {
            continue;
        }
        Json* const holder = resolve(compared.layout.json, compared.layoutWalk.elements.at(found->second).path);
        if (auto* const object = holder == nullptr ? nullptr : std::get_if<Json::object_t>(&holder->data)) {
            object->insert_or_assign(std::string{kHolderMark}, Json(addition.place.parent));
        }
    }
}

// NOLINTBEGIN(misc-no-recursion): JSON nests; parseJson bounds the depth at 64.

/// @brief The pointer of the element marked as holder @p parent in @p json; nothing when it has none.
[[nodiscard]] std::optional<std::string> markedHolder(Json const& json, std::string const& parent,
                                                      std::string const& path = {}) {
    if (auto const* const object = std::get_if<Json::object_t>(&json.data)) {
        // NOLINTNEXTLINE(readability-qualified-auto): an iterator, a pointer only in some libraries
        if (auto const mark = object->find(kHolderMark); mark != object->end()) {
            if (auto const* const named = std::get_if<std::string>(&mark->second.data);
                named != nullptr && *named == parent) {
                return path;
            }
        }
        for (auto const& [key, value] : *object) {
            if (auto found = markedHolder(value, parent, pointerAppend(path, key))) {
                return found;
            }
        }
    } else if (auto const* const array = std::get_if<Json::array_t>(&json.data)) {
        for (std::size_t at = 0; at < array->size(); ++at) {
            if (auto found = markedHolder(array->at(at), parent, pointerAppend(path, at))) {
                return found;
            }
        }
    }
    return std::nullopt;
}

/// @brief Takes the marks out again.
void unmark(Json& json) {
    if (auto* const object = std::get_if<Json::object_t>(&json.data)) {
        // NOLINTNEXTLINE(readability-qualified-auto): an iterator, a pointer only in some libraries
        if (auto const mark = object->find(kHolderMark); mark != object->end()) {
            object->erase(mark);
        }
        for (auto& [key, value] : *object) {
            unmark(value);
        }
    } else if (auto* const array = std::get_if<Json::array_t>(&json.data)) {
        for (Json& item : *array) {
            unmark(item);
        }
    }
}

/// @brief The parts the `place` nodes in @p json name.
void placedIn(Json const& json, std::set<std::string, std::less<>>& out) {
    if (auto const* const object = std::get_if<Json::object_t>(&json.data)) {
        Json::object_t::const_iterator const kind = object->find("kind");
        Json::object_t::const_iterator const part = object->find("part");
        if (kind != object->end() && part != object->end()) {
            auto const* const named = std::get_if<std::string>(&kind->second.data);
            auto const* const name = std::get_if<std::string>(&part->second.data);
            if (named != nullptr && *named == "place" && name != nullptr) {
                out.insert(*name);
            }
        }
        for (auto const& [key, value] : *object) {
            placedIn(value, out);
        }
    } else if (auto const* const array = std::get_if<Json::array_t>(&json.data)) {
        for (Json const& item : *array) {
            placedIn(item, out);
        }
    }
}

// NOLINTEND(misc-no-recursion)

/// @brief Gives the copy the parts of the base that what was taken over places, and takes out those nothing places any
///        more: a part that is placed nowhere is refused.
void settleParts(Json& json, Json& baseJson) {
    auto* const document = std::get_if<Json::object_t>(&json.data);
    Json const* const view = resolve(json, "/view");
    if (document == nullptr || view == nullptr) {
        return;
    }
    Json::object_t kept;
    std::set<std::string, std::less<>> wanted;
    placedIn(*view, wanted);
    std::vector<std::string> pending{wanted.begin(), wanted.end()};
    while (!pending.empty()) {
        std::string const name = std::move(pending.back());
        pending.pop_back();
        std::string const path = pointerAppend("/parts", name);
        Json const* part = resolve(json, path);
        if (part == nullptr) {
            part = resolve(baseJson, path);
        }
        if (part == nullptr) {
            continue;
        }
        kept.insert_or_assign(name, *part);
        std::set<std::string, std::less<>> inside;
        placedIn(*part, inside);
        for (std::string const& next : inside) {
            if (wanted.insert(next).second) {
                pending.push_back(next);
            }
        }
    }
    if (!kept.empty()) {
        document->insert_or_assign("parts", Json(std::move(kept)));
    } else if (auto* const none = document->find("parts"); none != document->end()) {
        document->erase(none);
    }
}

/// @brief @p json with the base's element at @p from, which is @p addition, inserted at its place.
[[nodiscard]] std::expected<Json, Refusal> inserted(Json json, Compared& compared, LayoutAddition const& addition,
                                                    std::string const& from) {
    std::string holder;
    if (!addition.place.parent.empty()) {
        auto found = markedHolder(json, addition.place.parent);
        if (!found) {
            return refusedAt("", "`" + addition.id + "` sits inside `" + addition.place.parent +
                                     "` in the base, which this custom screen does not have");
        }
        holder = *std::move(found);
    }
    std::string const member = holder + addition.place.path;
    Json value = *resolve(compared.base.json, from);
    Json* const target = resolve(json, member);
    std::string path = member;
    if (addition.place.index) {
        if (target == nullptr) {
            Json::array_t list;
            list.push_back(std::move(value));
            value = Json(std::move(list));
        } else if (auto const* const array = std::get_if<Json::array_t>(&target->data)) {
            path = pointerAppend(member, std::min(*addition.place.index, array->size()));
        } else {
            return refusedAt(member, "`" + addition.id + "` goes into a list here, and this is not one");
        }
    } else if (target != nullptr) {
        return refusedAt(member, "`" + addition.id + "` goes here, and this custom screen has something else here");
    }
    Json::array_t operations;
    operations.push_back(operation("add", std::move(path), std::move(value)));
    return patched(std::move(json), std::move(operations));
}

/// @brief Refuses a choice whose key names no change.
[[nodiscard]] std::optional<Refusal> unknownChoice(LayoutChanges const& changes, LayoutChoices const& choices) {
    for (auto const& [key, choice] : choices.added) {
        if (std::ranges::none_of(changes.added, [&key](LayoutAddition const& item) { return item.key == key; })) {
            return Refusal{.document = {}, .path = {}, .reason = "no addition is named `" + key + "`"};
        }
    }
    for (auto const& [key, choice] : choices.removed) {
        if (std::ranges::none_of(changes.removed, [&key](LayoutRemoval const& item) { return item.key == key; })) {
            return Refusal{.document = {}, .path = {}, .reason = "no removal is named `" + key + "`"};
        }
    }
    return std::nullopt;
}

}  // namespace

std::expected<FieldVersion, Refusal> baseVersion(std::string_view base, ActionSchemaLookup const& schemas) {
    auto loaded = load(base);
    if (!loaded) {
        return std::unexpected(std::move(loaded.error()));
    }
    return versionOf(walk(loaded->document), schemas);
}

std::expected<LayoutChanges, Refusal> layoutChanges(std::string_view base, ActionSchemaLookup const& baseSchemas,
                                                    std::string_view layout) {
    auto compared = compare(base, baseSchemas, layout);
    if (!compared) {
        return std::unexpected(std::move(compared.error()));
    }
    return std::move(compared->changes);
}

std::expected<std::string, Refusal> withKnownVersion(std::string_view document, FieldVersion const& version) {
    auto json = parseJson(document);
    if (!json) {
        return refusedAt("", std::move(json.error()));
    }
    auto* const object = std::get_if<Json::object_t>(&json->data);
    if (object == nullptr) {
        return refusedAt("", "a document is a JSON object");
    }
    object->insert_or_assign(std::string{kKnownVersionKey}, Json(version.text()));
    return written(*json);
}

std::expected<std::string, Refusal> applyLayoutChoices(std::string_view base, ActionSchemaLookup const& baseSchemas,
                                                       std::string_view layout, LayoutChoices const& choices) {
    auto compared = compare(base, baseSchemas, layout);
    if (!compared) {
        return std::unexpected(std::move(compared.error()));
    }
    if (auto refusal = unknownChoice(compared->changes, choices)) {
        return std::unexpected(std::move(*refusal));
    }
    markHolders(*compared);
    auto json = trimmed(*compared, choices);
    for (std::size_t at = 0; at < compared->addedPaths.size(); ++at) {
        LayoutAddition const& addition = compared->changes.added.at(at);
        auto const choice = choices.added.find(addition.key);
        if (!json || choice == choices.added.end() || choice->second != AddedChoice::TakeOver) {
            continue;
        }
        json = inserted(*std::move(json), *compared, addition, compared->addedPaths.at(at));
    }
    if (!json) {
        return std::unexpected(std::move(json.error()));
    }
    unmark(*json);
    settleParts(*json, compared->base.json);
    auto* const object = std::get_if<Json::object_t>(&json->data);
    object->insert_or_assign(std::string{kKnownVersionKey}, Json(compared->changes.baseVersion.text()));
    auto text = written(*json);
    if (!text) {
        return text;
    }
    if (auto result = load(*text); !result) {
        return std::unexpected(std::move(result.error()));
    }
    return text;
}

}  // namespace morph::ui
