// SPDX-License-Identifier: Apache-2.0

#pragma once

/// @file forms/views.hpp
/// @brief View-schema generation: composes a registered query action's
///        result rows with an optional row-opener action and row/collection
///        action buttons into a list/table or master-detail **screen**
///        descriptor.
///
/// Where `morph::forms::schemaJson<A>()` describes *one action*, this header
/// describes a *set* of related actions — a query, an edit, a delete — as a
/// single, additional JSON document, `morph::views::viewSchemaJson<V>()`,
/// emitted alongside (never merged into) the action schemas. See
/// docs/spec/forms/views.md.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <glaze/glaze.hpp>
#include <morph/export.hpp>
#include <morph/util/json_write.hpp>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../core/registry.hpp"
#include "forms.hpp"

namespace morph::views {

/// @brief Where a view action button appears: opened per row, or once for
///        the whole collection.
enum class ActionScope : std::uint8_t { Row, Collection };

/// @brief Maps one target-action wire field to a row wire field, so a row's
///        current value prefills the action's draft before it fires.
struct BindEntry {
    /// @brief Wire field name on the target action.
    std::string_view actionField;
    /// @brief Wire field name on the query action's row type.
    std::string_view rowField;
};

/// @brief One action a view screen can fire — the row opener (`v-rowAction`)
///        or an entry of `v-actions`.
///
/// Always built by `describeAction<Action>(...)`, never constructed by hand,
/// so `actionTypeId` always reflects a real, registered
/// `ActionTraits<Action>::typeId()` rather than a hand-typed, unchecked
/// string (contrast `morph::forms::Choice`'s `OptionsAction` NTTP, which
/// *is* an unchecked string — see docs/spec/forms/choice.md, "Limitations").
struct ActionDescriptor {
    /// @brief Registered type id of the target action.
    std::string_view actionTypeId;
    /// @brief Button label. Empty means "use the action type id as-is".
    std::string_view label{};
    /// @brief Row button vs. collection-wide button.
    ActionScope scope{ActionScope::Row};
    /// @brief Field-name mapping applied to prefill the target action's
    ///        draft from the activating row. Empty for an action that needs
    ///        no row context (e.g. a collection-scope "create").
    std::span<const BindEntry> bind{};
    /// @brief Whether a renderer must confirm before firing this action.
    bool confirm{false};
};

/// @brief Builds an `ActionDescriptor` for @p Action, resolving its wire type
///        id from the real, registered `ActionTraits<Action>` rather than a
///        hand-typed string.
/// @tparam Action Registered action type — `BRIDGE_REGISTER_ACTION` for
///                @p Action must already have run earlier in this
///                translation unit, or `ActionTraits<Action>` is incomplete
///                and this fails to compile.
/// @param label   Button label. Defaults to empty ("use the action type id").
/// @param scope   Row button vs. collection-wide button. Defaults to `Row`.
/// @param bind    Field-name mapping prefilling the action's draft from the
///                activating row. Defaults to empty (no prefill).
/// @param confirm Whether a renderer must confirm before firing. Defaults to
///                `false`.
/// @return The populated descriptor.
template <typename Action>
[[nodiscard]] consteval ActionDescriptor describeAction(std::string_view label = {},
                                                        ActionScope scope = ActionScope::Row,
                                                        std::span<const BindEntry> bind = {}, bool confirm = false) {
    return ActionDescriptor{
        .actionTypeId = ::morph::model::ActionTraits<Action>::typeId(),
        .label = label,
        .scope = scope,
        .bind = bind,
        .confirm = confirm,
    };
}

/// @brief Declare-to-override entry for one derived column of a collection
///        view.
///
/// Supplying a `static constexpr std::array<ColumnOverride, N> columns` on a
/// view descriptor reorders, relabels, hides, or subsets the columns
/// `viewSchemaJson` would otherwise derive from the query's row type; a
/// `field` naming a wire key the row type does not have is emitted as a bare
/// column (schema generation never throws — see docs/spec/forms/forms.md).
struct ColumnOverride {
    /// @brief Wire field name on the query action's row type.
    std::string_view field;
    /// @brief Column header. Empty means "use `field` as-is".
    std::string_view label{};
    /// @brief Column present in the row model but not displayed.
    bool hidden{false};
};

/// @brief Tag type: `V::kind` selects a plain list/table screen.
struct CollectionView {};

/// @brief Tag type: `V::kind` selects a list + inline/side editor screen.
///        Introduces no JSON keys beyond `CollectionView` — purely a
///        rendering choice a conformant renderer may act on.
struct MasterDetailView {};

namespace detail {

/// @brief `false` for every type; specialised `true` for `std::vector<...>`.
template <typename T>
inline constexpr bool isStdVector = false;

/// @brief Specialisation: `true` for any `std::vector<T, Alloc>`.
template <typename T, typename Alloc>
inline constexpr bool isStdVector<std::vector<T, Alloc>> = true;

/// @brief `"collection"` / `"master-detail"` for the two kind tags.
template <typename Kind>
struct ViewKindNameImpl;

template <>
struct ViewKindNameImpl<CollectionView> {
    static constexpr std::string_view value = "collection";
};

template <>
struct ViewKindNameImpl<MasterDetailView> {
    static constexpr std::string_view value = "master-detail";
};

/// @brief The `v-kind` wire string for kind tag @p Kind.
template <typename Kind>
inline constexpr std::string_view viewKindName = ViewKindNameImpl<Kind>::value;

/// @brief Concept: `V` declares an optional `static constexpr` title.
template <typename V>
concept HasViewTitle = requires { V::title; };

/// @brief Concept: `V` declares an optional `static constexpr` row key.
template <typename V>
concept HasRowKey = requires { V::rowKey; };

/// @brief Concept: `V` declares an optional column-override list.
template <typename V>
concept HasColumnOverrides = requires {
    std::begin(V::columns);
    std::end(V::columns);
};

/// @brief Concept: `V` declares an optional row-opener action descriptor.
template <typename V>
concept HasRowActionDescriptor = requires { V::rowAction; };

/// @brief Concept: `V` declares an optional action-button list.
template <typename V>
concept HasViewActions = requires {
    std::begin(V::actions);
    std::end(V::actions);
};

/// @brief The node a property's schema resolves to: its `$defs` entry when it
///        is a `$ref`, else the property itself. A nullable property, which
///        glaze writes for `std::optional<T>` as `anyOf` of `T` and `null`,
///        resolves through its `T` alternative.
/// @param rowDom The row type's schema DOM.
/// @param prop   A property node.
/// @return The resolved node; the unresolved one when the reference does not resolve.
[[nodiscard]] inline glz::generic_u64 const* resolveSchemaRef(glz::generic_u64 const& rowDom,
                                                              glz::generic_u64 const& prop) {
    using ::morph::forms::detail::findMember;
    auto const* node = &prop;
    if (auto const* const anyOf = findMember(prop, "anyOf"); anyOf != nullptr && anyOf->is_array()) {
        for (auto const& alternative : anyOf->get_array()) {
            auto const* const type = findMember(alternative, "type");
            if (type == nullptr || !type->is_string() || type->get_string() != "null") {
                node = &alternative;
                break;
            }
        }
    }
    auto const* const ref = findMember(*node, "$ref");
    if (ref == nullptr || !ref->is_string()) {
        return node;
    }
    auto const& refText = ref->get_string();
    auto const defName = refText.substr(refText.find_last_of('/') + 1);
    auto const* const defs = findMember(rowDom, "$defs");
    auto const* const def = (defs == nullptr) ? nullptr : findMember(*defs, defName);
    return def == nullptr ? node : def;
}

/// @brief A property's JSON-Schema `type`, ignoring a `null` alternative.
/// @param node A resolved property node.
/// @return The type name, or empty when the node declares none.
[[nodiscard]] inline std::string schemaType(glz::generic_u64 const& node) {
    auto const* const type = ::morph::forms::detail::findMember(node, "type");
    if (type == nullptr) {
        return {};
    }
    if (type->is_string()) {
        return type->get_string();
    }
    if (type->is_array()) {
        for (auto const& alternative : type->get_array()) {
            if (alternative.is_string() && alternative.get_string() != "null") {
                return alternative.get_string();
            }
        }
    }
    return {};
}

/// @brief The string a schema node holds under @p key, or empty.
/// @param node A schema node.
/// @param key  The member's name.
/// @return The member's text, or empty when it is absent or not a string.
[[nodiscard]] inline std::string schemaText(glz::generic_u64 const& node, std::string_view key) {
    auto const* const member = ::morph::forms::detail::findMember(node, key);
    return (member != nullptr && member->is_string()) ? member->get_string() : std::string{};
}

/// @brief The table column kind of a row property (spec 7 §4), by the names
///        `morph::table::ColumnKind` reads: `integer`, `decimal`, `quantity`,
///        `number`, `text`, `date`, `dateTime`, `bool`, `custom`, `measure`.
///
/// `x-comparator` makes a column `custom`; `x-measure` makes it `measure`,
/// tested before the exact-value rule since a measure's object has `num` and
/// `den` too; an exact value (`num`/`den`) is
/// `quantity` when it carries units and `decimal` otherwise; an integer with
/// `x-widget` `epochDays` or `epochSeconds` is a `date` or `dateTime`; a
/// string with `format` `date` or `date-time` likewise; a boolean is `bool`;
/// any other number is `number`; anything else is `text`.
/// @param rowDom The row type's schema DOM.
/// @param prop   The property node.
/// @return The kind's name.
[[nodiscard]] inline std::string_view inferColumnKind(glz::generic_u64 const& rowDom, glz::generic_u64 const& prop) {
    using ::morph::forms::detail::findMember;
    if (findMember(prop, "x-comparator") != nullptr) {
        return "custom";
    }
    if (auto const* const measure = findMember(prop, "x-measure");
        measure != nullptr && measure->is_boolean() && measure->get_boolean()) {
        return "measure";
    }
    auto const& node = *resolveSchemaRef(rowDom, prop);
    auto const* const properties = findMember(node, "properties");
    if (properties != nullptr && findMember(*properties, "num") != nullptr &&
        findMember(*properties, "den") != nullptr) {
        bool const units = findMember(prop, "ExtUnits") != nullptr || findMember(node, "ExtUnits") != nullptr;
        return units ? "quantity" : "decimal";
    }
    auto const type = schemaType(node);
    auto const widget = schemaText(prop, "x-widget");
    auto const format = schemaText(node, "format");
    if (type == "integer") {
        if (widget == "epochDays") {
            return "date";
        }
        return widget == "epochSeconds" ? "dateTime" : "integer";
    }
    if (type == "number") {
        return "number";
    }
    if (type == "boolean") {
        return "bool";
    }
    if (format == "date") {
        return "date";
    }
    if (format == "date-time") {
        return "dateTime";
    }
    return "text";
}

/// @brief Builds one `v-columns` entry, copying `x-decimalPlaces` /
///        `ExtUnits` off @p rowDom's property node (and, via its `$ref`, the
///        resolved `$def`) when @p field names a `Quantity` property.
/// @param rowDom  The row type's own `morph::forms::schemaJson<Row>()`,
///                parsed into a DOM.
/// @param field   Wire field name on the row type.
/// @param label   Column header.
/// @param hidden  Whether the column is present in the row model but not
///                displayed.
/// @return The `v-columns` entry.
[[nodiscard]] inline glz::generic_u64 buildColumnEntry(glz::generic_u64 const& rowDom, std::string const& field,
                                                       std::string const& label, bool hidden) {
    glz::generic_u64 entry{};
    entry["field"] = field;
    entry["label"] = label;
    if (hidden) {
        entry["v-hidden"] = true;
    }
    // Deliberately still a subscript, and one of only two reads in this file
    // that are: `"properties"` is guaranteed present rather than merely
    // likely. glaze's schema writer emits the key unconditionally for every
    // reflectable aggregate (measured -- see deriveColumns below), and
    // deriveColumns, this function's only caller, has already returned "[]"
    // if it were absent. A findMember null check here would add a second
    // branch nothing can take -- untestable code and a future branch-coverage
    // allowlist entry, which is a cost not worth paying for a check that can
    // never fire (see `docs/spec/forms/forms.md`, "Reading the DOM with
    // `findMember`").
    auto const& propsObj = rowDom["properties"].get_object();
    auto iter = propsObj.find(field);
    if (iter == propsObj.end()) {
        return entry;  // declared/derived field not on the row type: bare column, no crash
    }
    auto const& prop = iter->second;
    if (auto const* const decimals = ::morph::forms::detail::findMember(prop, "x-decimalPlaces")) {
        // A *write* into the entry being built: `operator[]`'s insert is the
        // behaviour wanted, exactly as for `forms.hpp`'s writes. Converting a
        // write to a null check would change behaviour rather than make it
        // safe. The directive is here, and on the two below, because
        // `clang-tidy-diff` reports on changed lines and these lines sit in
        // the diff alongside the read beside them.
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
        entry["x-decimalPlaces"] = *decimals;
    }
    // A Quantity field's ExtUnits sits directly on the property node when its
    // Quantity type occurs only once in Row (glaze inlines a single-use
    // struct schema in place); glaze only promotes the schema to a `$defs`
    // entry (referenced back via `$ref`) when the *same* Quantity type
    // occurs on more than one property (see forms.md's "CFSharedDefFields"
    // fixture) — deriveColumns must read whichever shape schemaJson<Row>()
    // actually produced for this particular row type.
    // What a table needs beyond the forms view: the column's kind, the
    // schema's title (the header a table shows when no label is declared),
    // the unit alternatives a quantity column offers, the values of a closed
    // set, the name of a custom comparator, the data level the column's
    // cells need, and the declared group it is in. Each is a write into the
    // entry being built; see the directive above.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
    entry["kind"] = std::string{inferColumnKind(rowDom, prop)};
    for (std::string_view const key : {"title", "x-unitAlternatives", "x-comparator", "x-level", "x-column-group"}) {
        if (auto const* const value = ::morph::forms::detail::findMember(prop, key)) {
            // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
            entry[std::string{key}] = *value;
        }
    }
    auto const& resolved = *resolveSchemaRef(rowDom, prop);
    if (auto const* const values = ::morph::forms::detail::findMember(resolved, "enum")) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
        entry["enum"] = *values;
    } else if (auto const* const oneOf = ::morph::forms::detail::findMember(resolved, "oneOf");
               oneOf != nullptr && oneOf->is_array()) {
        glz::generic_u64::array_t constants;
        for (auto const& option : oneOf->get_array()) {
            if (auto const* const constant = ::morph::forms::detail::findMember(option, "const")) {
                constants.push_back(*constant);
            }
        }
        if (!constants.empty()) {
            // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
            entry["enum"] = constants;
        }
    }
    if (auto const* const units = ::morph::forms::detail::findMember(prop, "ExtUnits")) {
        // A write; see the directive above.
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
        entry["ExtUnits"] = *units;
    } else if (auto const* const defUnits = ::morph::forms::detail::findMember(resolved, "ExtUnits")) {
        // A write; see the directive above.
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
        entry["ExtUnits"] = *defUnits;
    }
    return entry;
}

/// @brief Derives (or, when `V::columns` is declared, overrides) the
///        `v-columns` array for row type @p Row, reusing
///        `morph::forms::schemaJson<Row>()` as the single source of each
///        field's declaration order, `x-decimalPlaces`, and `ExtUnits` — the
///        same schema a standalone form for `Row` would carry.
/// @tparam V   View descriptor (only `HasColumnOverrides<V>` is consulted).
/// @tparam Row The query action's row element type (a plain, reflectable,
///             default-constructible aggregate).
/// @return The `v-columns` array, JSON-encoded.
template <typename V, typename Row>
[[nodiscard]] std::string deriveColumns() {
    glz::generic_u64 rowDom{};
    // Both halves of this condition are untestable dead code, kept only as
    // defense-in-depth (cheaper to leave in than to prove absent at every
    // call site). The `glz::read_json` half guards against `schemaJson<Row>()`
    // returning text that isn't valid JSON at all -- only possible if
    // `glz::write_json_schema<Row>()` itself fails (forms.md, "Total schema
    // failure yields an empty string"), which glaze's own schema writer does
    // not do for a real, compilable, default-constructible reflectable
    // aggregate. The `!rowDom.contains("properties")` half was once believed
    // reachable for a Row with no reflected members (VtEmptyRow in
    // test_views.cpp) -- direct measurement disproved that: glaze's schema
    // writer emits a `"properties":{}` key unconditionally for every
    // reflectable aggregate, including a zero-member one (confirmed via a
    // standalone `glz::write_json_schema<T>()` probe: `{"type":"object",
    // "properties":{},"additionalProperties":false,"title":"T"}`), so
    // `rowDom` always has a `"properties"` entry regardless of Row's member
    // count. `VtEmptyRow`'s `"[]"` result comes from the ordinary
    // fallthrough below (an empty `properties` object iterates zero entries,
    // producing an empty `columns` array), not from this early return --
    // `llvm-cov` confirms 0 hits on this branch's body across all 10
    // instantiations this suite exercises.
    if (glz::read_json(rowDom, ::morph::forms::schemaJson<Row>()) || !rowDom.contains("properties")) {
        return "[]";
    }
    glz::generic_u64::array_t columns{};
    if constexpr (HasColumnOverrides<V>) {
        for (auto const& colOverride : V::columns) {
            auto const label =
                colOverride.label.empty() ? std::string{colOverride.field} : std::string{colOverride.label};
            columns.emplace_back(buildColumnEntry(rowDom, std::string{colOverride.field}, label, colOverride.hidden));
        }
    } else {
        // Guaranteed present -- the early return above has already tested it.
        // See buildColumnEntry for why this stays a subscript.
        auto const& propsObj = rowDom["properties"].get_object();
        std::vector<std::pair<std::string, std::uint64_t>> ordered;
        ordered.reserve(propsObj.size());
        for (auto const& [name, prop] : propsObj) {
            // A member the schema hides is not a column; an explicit override
            // list may still name it.
            if (auto const* const hiddenNode = ::morph::forms::detail::findMember(prop, "x-hidden");
                hiddenNode != nullptr && hiddenNode->is_boolean() && hiddenNode->get_boolean()) {
                continue;
            }
            auto const* const orderNode = ::morph::forms::detail::findMember(prop, "x-order");
            auto const order = (orderNode == nullptr) ? 0 : orderNode->template get<std::uint64_t>();
            ordered.emplace_back(name, order);
        }
        std::ranges::sort(ordered, [](auto const& a, auto const& b) { return a.second < b.second; });
        for (auto const& [name, order] : ordered) {
            static_cast<void>(order);
            columns.emplace_back(buildColumnEntry(rowDom, name, name, false));
        }
    }
    return ::morph::json::write(columns).value_or("[]");
}

/// @brief Builds one `v-rowAction` / `v-actions` entry from an
///        `ActionDescriptor`.
/// @param descriptor          The descriptor to serialise.
/// @param includeButtonFields `true` for `v-actions` entries (adds `label`,
///                            `scope`, and `confirm` when set); `false` for
///                            `v-rowAction` (only `action` and `bind`).
/// @return The JSON node.
[[nodiscard]] inline glz::generic_u64 buildActionNode(ActionDescriptor const& descriptor, bool includeButtonFields) {
    glz::generic_u64 node{};
    node["action"] = std::string{descriptor.actionTypeId};
    if (includeButtonFields) {
        node["label"] = std::string{descriptor.label.empty() ? descriptor.actionTypeId : descriptor.label};
        node["scope"] = std::string{descriptor.scope == ActionScope::Row ? "row" : "collection"};
        if (descriptor.confirm) {
            node["confirm"] = true;
        }
    }
    if (!descriptor.bind.empty()) {
        glz::generic_u64 bindNode{};
        for (auto const& entry : descriptor.bind) {
            bindNode[std::string{entry.actionField}] = std::string{entry.rowField};
        }
        node["bind"] = bindNode;
    }
    return node;
}

/// @brief Builds the complete `viewSchemaJson<V>()` document.
/// @tparam V View descriptor.
/// @return The view-schema JSON, or an empty string on internal DOM failure
///         (schema generation never throws — see docs/spec/forms/forms.md).
template <typename V>
[[nodiscard]] std::string buildViewSchema() {
    using Query = typename V::query;
    using Result = typename ::morph::model::ActionTraits<Query>::Result;

    glz::generic_u64 dom{};
    dom["v-kind"] = std::string{viewKindName<typename V::kind>};
    dom["v-query"] = std::string{::morph::model::ActionTraits<Query>::typeId()};
    if constexpr (HasViewTitle<V>) {
        dom["v-title"] = std::string{V::title};
    } else {
        dom["v-title"] = std::string{::morph::model::ActionTraits<Query>::typeId()};
    }
    if constexpr (HasRowKey<V>) {
        dom["v-rowKey"] = std::string{V::rowKey};
    } else {
        dom["v-rowKey"] = std::string{"id"};
    }

    // The row element type is the query result itself when it is a
    // std::vector<...>, else its first array-valued member, in declaration
    // order — the same two shapes a Choice reads its option rows from.
    std::string columnsJson = "[]";
    if constexpr (isStdVector<Result>) {
        using Row = typename std::remove_cvref_t<Result>::value_type;
        columnsJson = deriveColumns<V, Row>();
    } else {
        Result probe{};
        bool found = false;
        ::morph::forms::detail::forEachNamedMember(probe,
                                                   [&]<std::size_t I>(std::string_view name, const auto& member) {
                                                       static_cast<void>(name);
                                                       static_cast<void>(I);
                                                       using Member = std::remove_cvref_t<decltype(member)>;
                                                       if constexpr (isStdVector<Member>) {
                                                           if (!found) {
                                                               using Row = typename Member::value_type;
                                                               columnsJson = deriveColumns<V, Row>();
                                                               found = true;
                                                           }
                                                       }
                                                   });
    }
    glz::generic_u64 columnsDom{};
    if (!glz::read_json(columnsDom, columnsJson)) {
        dom["v-columns"] = columnsDom;
    }

    if constexpr (HasRowActionDescriptor<V>) {
        dom["v-rowAction"] = buildActionNode(V::rowAction, false);
    }
    if constexpr (HasViewActions<V>) {
        glz::generic_u64::array_t actionsArray{};
        for (auto const& descriptor : V::actions) {
            actionsArray.emplace_back(buildActionNode(descriptor, true));
        }
        dom["v-actions"] = actionsArray;
    }

    return ::morph::json::write(dom).value_or(std::string{});
}

}  // namespace detail

/// @brief Generates the view-schema JSON document for view descriptor @p V.
///
/// A **new, separate top-level document** from `morph::forms::schemaJson<A>()`
/// — never merged into any action schema. Computed once per type and cached,
/// exactly like `schemaJson<A>()` — and, like it, returned **by reference**:
/// the cache is created once per type per process, never mutated afterwards,
/// and lives until the process exits, so the reference stays valid for as long
/// as any caller could hold it. A caller that needs its own mutable copy asks
/// for one (`std::string mine = viewSchemaJson<V>();`).
/// @tparam V View descriptor: `using kind = CollectionView` (or
///           `MasterDetailView`); `using query = <registered query action>`;
///           optional `static constexpr std::string_view title`, `rowKey`,
///           `std::array<ColumnOverride, N> columns`,
///           `ActionDescriptor rowAction`, and
///           `std::array<ActionDescriptor, N> actions`.
/// @return Reference to the process-lifetime view-schema JSON for `V`.
template <typename V>
[[nodiscard]] const std::string& viewSchemaJson() {
    static const std::string cached = detail::buildViewSchema<V>();
    return cached;
}

/// @brief Traits specialisation that maps a view descriptor type to its
///        string type-id. Specialise via `BRIDGE_REGISTER_VIEW`.
/// @tparam V Concrete view descriptor type.
template <typename V>
struct ViewTraits;

/// @brief Process-level registry mapping a view's string type-id to its
///        `viewSchemaJson<V>()` provider, so a controller can enumerate every
///        registered view by name — parallels `ActionExecuteRegistry` for
///        actions (docs/spec/core/bridge.md), but a view registers no
///        executor, only a schema provider.
class ViewRegistry {
public:
    /// @brief Registers @p V's schema provider under @p viewId. A second
    ///        registration for the same @p viewId silently replaces the
    ///        first (last-write-wins, the same policy `ActionDispatcher`
    ///        and `ModelRegistryFactory` use — see docs/spec/core/registry.md).
    /// @tparam V     Concrete view descriptor type.
    /// @param viewId String type-id (`ViewTraits<V>::typeId()`).
    template <typename V>
    void registerView(std::string_view viewId) {
        // `-> const std::string&` explicitly: a deduced return type would decay
        // the reference to a value and reintroduce, inside the registry, the
        // per-call copy `viewSchemaJson<V>()` no longer makes.
        _providers.insert_or_assign(std::string{viewId}, []() -> const std::string& { return viewSchemaJson<V>(); });
    }

    /// @brief Returns the cached `viewSchemaJson<V>()` for @p viewId.
    ///
    /// Forwards the provider's reference through unchanged, so enumerating every
    /// registered view copies no schema text; the referent is
    /// `viewSchemaJson<V>()`'s process-lifetime cache.
    /// @param viewId String type-id previously passed to `registerView`.
    /// @return Reference to the process-lifetime view-schema JSON registered
    ///         under @p viewId.
    /// @throws std::runtime_error if no view is registered under @p viewId.
    [[nodiscard]] const std::string& schemaJson(std::string_view viewId) const {
        auto iter = _providers.find(std::string{viewId});
        if (iter == _providers.end()) {
            throw std::runtime_error("unknown view: " + std::string{viewId});
        }
        return iter->second();
    }

    /// @brief Returns every registered view id, in unspecified order.
    /// @return The registered view ids.
    [[nodiscard]] std::vector<std::string> viewIds() const {
        std::vector<std::string> ids;
        ids.reserve(_providers.size());
        for (auto const& entry : _providers) {
            ids.push_back(entry.first);
        }
        return ids;
    }

    /// @brief Returns the process-level singleton registry.
    /// @return Reference to the singleton.
    MORPH_API static ViewRegistry& instance();

private:
    std::unordered_map<std::string, std::function<const std::string&()>> _providers;
};

namespace detail {

/// @brief Static-init helper for `BRIDGE_REGISTER_VIEW`.
/// @tparam V     Concrete view descriptor type.
/// @param viewId String type-id to register @p V under.
/// @return Always `true` (so it can be assigned to an anonymous-namespace
///         `const bool` static initializer).
template <typename V>
inline bool registerViewOnce(std::string_view viewId) noexcept {
    ViewRegistry::instance().registerView<V>(viewId);
    return true;
}

}  // namespace detail

}  // namespace morph::views

// NOLINTBEGIN(cppcoreguidelines-macro-usage) — registration macro is the intended public API
// NOLINTBEGIN(bugprone-macro-parentheses)

/// @brief Registers view descriptor @p V with the string id @p NAME.
///
/// Specialises `morph::views::ViewTraits<V>` and registers @p V's
/// `viewSchemaJson<V>()` provider with the process-level `ViewRegistry` at
/// static-init time — parallels `BRIDGE_REGISTER_ACTION` (registry.hpp), but
/// a view has no dispatch path: it is metadata only, so this macro needs
/// only `<morph/core/registry.hpp>`, never `<morph/core/bridge.hpp>`.
/// @param V    Concrete, unqualified view descriptor type in scope at the
///             call site (bring a namespaced type into scope with
///             `using ns::V;` first — this macro pastes `V` into an
///             identifier, so it cannot be namespace-qualified).
/// @param NAME String literal used as the view's type-id.
// clang-format off -- public macro surface; see CONTRIBUTING.md, "Formatting/linting".
#define BRIDGE_REGISTER_VIEW(V, NAME)                                                                  \
    template <>                                                                                        \
    struct morph::views::ViewTraits<V> {                                                               \
        static constexpr std::string_view typeId() noexcept { return NAME; }                           \
    };                                                                                                 \
    namespace {                                                                                        \
    [[maybe_unused]] const bool bridge_view_reg_##V = morph::views::detail::registerViewOnce<V>(NAME); \
    }
// clang-format on

// NOLINTEND(bugprone-macro-parentheses)
// NOLINTEND(cppcoreguidelines-macro-usage)
