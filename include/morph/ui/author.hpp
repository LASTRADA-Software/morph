// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <algorithm>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <functional>
#include <glaze/glaze.hpp>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <morph/export.hpp>
#include <morph/util/json_write.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "../core/changes.hpp"
#include "../core/effects.hpp"
#include "../core/logger.hpp"
#include "../core/model_facts.hpp"
#include "../core/model_key.hpp"
#include "../core/redaction.hpp"
#include "../core/registry.hpp"
#include "../detail/fixed_string.hpp"
#include "../detail/reflected_member.hpp"
#include "../forms/engine/field_layout.hpp"
#include "../ui/document.hpp"
#include "../ui/value.hpp"
#include "../util/datetime.hpp"
#include "../util/rational.hpp"
#include "alignment.hpp"
#include "badge_style.hpp"
#include "banner_action_style.hpp"
#include "button_emphasis.hpp"
#include "button_style.hpp"
#include "control_shape.hpp"
#include "input_emphasis.hpp"
#include "select_search.hpp"
#include "text_align.hpp"

/// @file
/// @brief Server-side authoring of UI documents (spec 5 §11): typed builders that write a screen's JSON, and the
///        registration that validates it once — `loadDocument` with the builders' catalog facts, then the
///        accessibility rules.
///
/// The builders live in `morph::ui::author`, beside the view-tree builders of `morph::ui` that share their names; a
/// screen's source writes `namespace ui = morph::ui::author;`. Specified in `docs/spec/ui/author.md`.

namespace morph::ui::author {

// NOLINTBEGIN(bugprone-easily-swappable-parameters): a builder takes its operands in the order the document writes
// them, and most of them are expressions, which every C++ value converts to; distinct parameter types would make the
// builders unusable rather than safer.

/// @brief The value type of a handle whose value the screen cannot know when it is written: a query result read by
///        name, an element value, an event payload.
struct Any {};

/// @brief What a builder throws when it is given something a document cannot say, such as a field read from a
///        value that has no name. Registration turns it into a `Refusal` at the document's root.
class AuthoringError : public std::logic_error {
public:
    using std::logic_error::logic_error;
};

/// @brief Catalog facts of a model type that its C++ type does not show.
///
/// `stateless` defaults to the core fact, `morph::model::ModelFacts<Model>::stateless`, so a model that specialises
/// the core fact is stateless here too. Specialising this one instead tells the catalog alone.
/// @tparam Model The model type.
template <typename Model>
struct ModelFacts {
    /// @brief Whether a shared singleton is equivalent to a private instance.
    static constexpr bool stateless = ::morph::model::ModelFacts<Model>::stateless;
};

/// @brief Catalog facts of an action that its C++ type does not show. Specialise it for an action whose reply rows
///        carry server-calculated fields, whose reply carries a secret, or which sends a credential.
/// @tparam Action The action type.
template <typename Action>
struct ActionFacts {
    /// @brief Whether the action sends a credential: it does when it holds a `morph::Secret`.
    static constexpr bool credential = ::morph::holdsSecret<Action>();

    /// @brief The reply-row fields the server calculates; an `optimistic` write may not name them.
    /// @return The field names.
    [[nodiscard]] static std::vector<std::string> calculatedFields() { return {}; }

    /// @brief The reply fields the server marks `secret`.
    /// @return The field names.
    [[nodiscard]] static std::vector<std::string> secretFields() { return {}; }
};

/// @brief Satisfied when `Model` runs `Action`: the model has an `execute` that takes it, or the action runs itself
///        on the model through a static `invoke`, as a table's `Table.<id>` and `Table.<id>.describe` do.
template <typename Model, typename Action>
concept Runs = requires(Model& model, Action& action) { model.execute(action); } ||
               ::morph::model::detail::DeclaresInvoke<Model, Action>;

/// @brief Satisfied when `Model` has an `execute` that takes `Action`: an action of the model's own, which an
///        `evaluate` or a `mutation` may name. A table's actions run themselves and only read, so they are not.
template <typename Model, typename Action>
concept Executes = requires(Model& model, Action& action) { model.execute(action); };

namespace detail {

/// @brief The members of an action result that hold a list, when the result is a record.
/// @tparam Result The action's result type.
/// @return The names glaze writes them under, or `std::nullopt` when glaze does not write @p Result as a record.
template <typename Result>
[[nodiscard]] std::optional<std::vector<std::string>> listFields() {
    if constexpr (!std::is_class_v<Result> || (!glz::reflectable<Result> && !glz::glaze_object_t<Result>)) {
        return std::nullopt;
    } else {
        std::vector<std::string> names;
        [&names]<std::size_t... I>(std::index_sequence<I...>) {
            // An action whose result has no members expands the fold below to nothing.
            [[maybe_unused]] auto add = [&names]<std::size_t Index> {
                using Member =
                    std::remove_cvref_t<decltype(::morph::detail::reflectedMember<Index>(std::declval<Result&>()))>;
                if constexpr (glz::writable_array_t<Member>) {
                    names.emplace_back(glz::reflect<Result>::keys[Index]);
                }
            };
            (add.template operator()<I>(), ...);
        }(std::make_index_sequence<glz::reflect<Result>::size>{});
        return names;
    }
}

/// @brief The catalog's form of an action's declared effects.
/// @param actionId The action's id.
/// @return Its effects, or `std::nullopt` when it declared none: the action reads.
/// @throws morph::model::EffectsRegistrationError when the registered records and effects are invalid.
[[nodiscard]] inline std::optional<std::vector<ActionEffect>> effectsInfo(std::string_view actionId) {
    auto const declared = ::morph::effects::effectsOf(actionId);
    if (!declared) {
        return std::nullopt;
    }
    std::vector<ActionEffect> out;
    out.reserve(declared->size());
    for (auto const& effect : *declared) {
        // The instances a procedure acquired are known only to the server that ran it, which announces them in its
        // change event; a caller's catalog has nothing to name.
        if (effect.kind == ::morph::effects::Kind::ChangesInstanceOf) {
            continue;
        }
        std::string_view kind = "none";
        if (effect.kind == ::morph::effects::Kind::Updates) {
            kind = "updates";
        } else if (effect.kind == ::morph::effects::Kind::Changes) {
            kind = "changes";
        } else if (effect.kind == ::morph::effects::Kind::ChangesInstance) {
            kind = "changesInstance";
        }
        out.push_back(
            ActionEffect{.kind = std::string{kind},
                         .record = effect.record.empty() ? std::nullopt : std::optional<std::string>{effect.record}});
    }
    // A record derived from a changed one changes as a whole too. The server expands derivations before an event
    // leaves; stating them here as well lets the caller's own reply mark entries holding the derived record, which
    // matters in process, where no event comes back.
    ::morph::effects::Changes derived;
    for (auto const& effect : *declared) {
        if (!effect.record.empty() &&
            (effect.kind == ::morph::effects::Kind::Updates || effect.kind == ::morph::effects::Kind::Changes)) {
            ::morph::effects::detail::addDerivedChanges(::morph::effects::detail::resolved(), effect.record, derived);
        }
    }
    for (auto const& change : derived.records) {
        ActionEffect added{.kind = "changes", .record = change.record};
        if (std::ranges::find(out, added) == out.end()) {
            out.push_back(std::move(added));
        }
    }
    return out;
}

/// @brief The catalog's form of the records an action's result holds.
/// @param actionId The action's id.
/// @return One entry per record; empty when the result holds none.
/// @throws morph::model::EffectsRegistrationError when the registered records and effects are invalid.
[[nodiscard]] inline std::vector<ActionRecordInfo> recordsInfo(std::string_view actionId) {
    std::vector<ActionRecordInfo> out;
    for (auto const& held : ::morph::effects::recordsOf(actionId)) {
        out.push_back(ActionRecordInfo{.record = held.record,
                                       .keyField = held.keyField,
                                       .paths = held.paths,
                                       .open = held.open,
                                       .partial = held.partial,
                                       .opaque = held.opaque});
    }
    return out;
}

/// @brief The schema a client is answered for an action: `Action`'s description as its model's `schemas` document
///        lists it, read through `actionSchemas`.
/// @tparam Action The action type.
/// @param actionId The action's id.
/// @return The schema; empty when the description cannot be produced (an action whose `formRules` no submission could
///         satisfy), for which a client is answered none either.
template <typename Action>
[[nodiscard]] std::optional<std::string> actionSchema(std::string const& actionId) {
    std::string schema;
    try {
        schema = ::morph::model::detail::actionDescription<Action>().schema;
    } catch (std::exception const&) {
        return std::nullopt;
    }
    // The one-entry document `ActionDispatcher::schemasJson` would write for the action.
    std::string const document = "{" + ::morph::json::write(actionId).value_or(std::string{"\"\""}) + ":" +
                                 (schema.empty() ? std::string{"{}"} : schema) + "}";
    auto schemas = actionSchemas(document);
    auto const found = schemas.find(actionId);
    if (found == schemas.end()) {
        return std::nullopt;
    }
    return std::move(found->second);
}

}  // namespace detail

/// @brief The catalog facts the builders gathered from the model and action types a screen names.
struct CatalogFacts {
    /// @brief Model facts by registered type id.
    std::map<std::string, ModelInfo, std::less<>> models;
    /// @brief Action facts by action id.
    std::map<std::string, ActionInfo, std::less<>> actions;
    /// @brief The `v-*` view documents `collection` nodes build from, by the action of their `v-query`.
    std::map<std::string, std::string, std::less<>> views;
    /// @brief The `w-*` wizard documents `wizard` nodes build from, by the action of their first step.
    std::map<std::string, std::string, std::less<>> wizards;
    /// @brief Each action's schema, as a client is answered it (`detail::actionSchema`), by action id.
    std::map<std::string, std::string, std::less<>> schemas;

    /// @brief The first action two different view or wizard documents were recorded for, as a sentence; empty when
    ///        none was. A node names its document by the action, so a screen or a registry with such facts is refused.
    std::string clash;

    /// @brief Adds another set of facts; a fact already present is kept, and a view or wizard document that differs
    ///        from the one present is told by `clash`.
    /// @param other The facts to add.
    void merge(CatalogFacts const& other) {
        for (auto const& [type, info] : other.models) {
            models.emplace(type, info);
        }
        for (auto const& [action, info] : other.actions) {
            actions.emplace(action, info);
        }
        if (clash.empty()) {
            clash = other.clash;
        }
        keep(views, other.views, "views");
        keep(wizards, other.wizards, "wizards");
        schemas.insert(other.schemas.begin(), other.schemas.end());
    }

    /// @brief Records a model type.
    /// @tparam Model The model type; `::morph::model::ModelTraits<Model>` names its type id.
    template <typename Model>
    void model() {
        models.emplace(
            std::string{::morph::model::ModelTraits<Model>::typeId()},
            ModelInfo{.stateless = ModelFacts<Model>::stateless, .keyed = ::morph::model::KeyedModel<Model>});
    }

    /// @brief Records an action as one of a model type's.
    /// @tparam Model  The model type that runs it.
    /// @tparam Action The action type; `::morph::model::ActionTraits<Action>` names its id.
    /// @throws morph::model::EffectsRegistrationError when the registered records and effects are invalid: the
    ///         action's effects and records are read from the process registry here, so a misconfigured registry
    ///         fails at the start, not on a client's first watch.
    template <typename Model, typename Action>
        requires Runs<Model, Action>
    void action() {
        model<Model>();
        auto const actionId = std::string{::morph::model::ActionTraits<Action>::typeId()};
        if (std::optional<std::string> schema = detail::actionSchema<Action>(actionId)) {
            schemas.emplace(actionId, std::move(*schema));
        }
        actions.emplace(
            actionId,
            ActionInfo{
                .modelType = std::string{::morph::model::ModelTraits<Model>::typeId()},
                .calculatedFields = ActionFacts<Action>::calculatedFields(),
                .secretFields = ActionFacts<Action>::secretFields(),
                .credential = ActionFacts<Action>::credential,
                .listFields =
                    detail::listFields<::morph::model::HandlerResultT<decltype(::morph::model::detail::invokeExecute(
                        std::declval<Model&>(), std::declval<Action&>()))>>(),
                .effects = detail::effectsInfo(actionId),
                .records = detail::recordsInfo(actionId),
            });
    }

    /// @brief The facts as a `ui::Catalog`.
    /// @return Lookups over a copy of the facts, so the catalog outlives this object.
    [[nodiscard]] Catalog catalog() const {
        auto shared = std::make_shared<CatalogFacts const>(*this);
        Catalog out;
        out.model = [shared](std::string_view typeId) -> std::optional<ModelInfo> {
            auto const found = shared->models.find(typeId);
            if (found == shared->models.end()) {
                return std::nullopt;
            }
            return found->second;
        };
        out.action = [shared](std::string_view actionId) -> std::optional<ActionInfo> {
            auto const found = shared->actions.find(actionId);
            if (found == shared->actions.end()) {
                return std::nullopt;
            }
            return found->second;
        };
        // Always present, as a client's is: a lookup present on one side only keeps a client from taking the
        // registration's load (`loadRepeats`).
        out.schema = documentLookup(schemas);
        // Left empty without documents, so a bundle that has none serves none.
        if (!views.empty()) {
            out.view = documentLookup(views);
        }
        if (!wizards.empty()) {
            out.wizard = documentLookup(wizards);
        }
        return out;
    }

private:
    // Adds documents to the ones held, telling the first that differs under a key already taken.
    void keep(std::map<std::string, std::string, std::less<>>& held,
              std::map<std::string, std::string, std::less<>> const& added, std::string_view kind) {
        for (auto const& [action, document] : added) {
            auto const [found, inserted] = held.emplace(action, document);
            if (!inserted && found->second != document && clash.empty()) {
                clash = "two different " + std::string{kind} + " are built over the action `" + action +
                        "`; give each an action of its own";
            }
        }
    }
};

template <typename T>
class Handle;

namespace detail {

/// @brief Whether a type is a `std::optional`.
/// @tparam T The type.
template <typename T>
struct IsOptional : std::false_type {};

/// @brief A `std::optional` is one.
/// @tparam T The engaged type.
template <typename T>
struct IsOptional<std::optional<T>> : std::true_type {};

/// @brief Whether a type is a `forms::Blankable`, whose JSON is its value, `null` or nothing.
/// @tparam T The type.
template <typename T>
struct IsBlankable : std::false_type {
    /// @brief The type a value of @p T holds: itself.
    using Held = T;
};

/// @brief A `forms::Blankable` is one.
/// @tparam T The type of its value.
template <typename T>
struct IsBlankable<::morph::forms::Blankable<T>> : std::true_type {
    /// @brief The type of its value.
    using Held = T;
};

/// @brief A type with one `std::optional` removed.
/// @tparam T The type.
template <typename T>
struct Unwrapped {
    /// @brief The type itself.
    using type = T;
};

/// @brief The engaged type of a `std::optional`.
/// @tparam T The engaged type.
template <typename T>
struct Unwrapped<std::optional<T>> {
    /// @brief The engaged type.
    using type = T;
};

/// @brief The type with one `std::optional` removed.
/// @tparam T The type.
template <typename T>
using UnwrappedT = Unwrapped<T>::type;

/// @brief Whether a type is a `std::vector`.
/// @tparam T The type.
template <typename T>
struct IsVector : std::false_type {};

/// @brief A `std::vector` is one.
/// @tparam T     The element type.
/// @tparam Alloc The allocator.
template <typename T, typename Alloc>
struct IsVector<std::vector<T, Alloc>> : std::true_type {};

/// @brief Whether a type is a `Handle`.
/// @tparam T The type.
template <typename T>
struct IsHandle : std::false_type {};

/// @brief A `Handle` is one.
/// @tparam T The handle's value type.
template <typename T>
struct IsHandle<Handle<T>> : std::true_type {};

/// @brief Whether a scalar value of one type can stand where a value of another is expected.
/// @tparam From The value's type, without `std::optional`.
/// @tparam To   The expected type, without `std::optional`.
/// @return True for `Any` on either side, the same type, or a conversion between them.
template <typename From, typename To>
[[nodiscard]] consteval bool scalarAssignable() {
    if constexpr (std::same_as<From, Any> || std::same_as<To, Any>) {
        return true;
    } else {
        return std::same_as<From, To> || std::is_convertible_v<From, To> || std::is_constructible_v<To, From>;
    }
}

/// @brief Whether an expression of one value type can stand where a value of another is expected. `null`
///        propagates through every expression, so an optional value may stand for a required one.
/// @tparam From The expression's value type.
/// @tparam To   The expected value type.
/// @return Whether it can.
template <typename From, typename To>
[[nodiscard]] consteval bool assignable() {
    using Source = UnwrappedT<From>;
    using Target = UnwrappedT<To>;
    if constexpr (IsVector<Source>::value && IsVector<Target>::value) {
        return scalarAssignable<UnwrappedT<typename Source::value_type>, UnwrappedT<typename Target::value_type>>();
    } else {
        return scalarAssignable<Source, Target>();
    }
}

/// @brief Satisfied by a C++ scalar a builder writes as a document constant.
template <typename L>
concept ScalarLiteral =
    std::same_as<L, bool> || (std::integral<L> && !std::same_as<L, char>) ||
    std::convertible_to<L const&, std::string_view> || std::same_as<L, math::Rational> || std::same_as<L, Decimal> ||
    std::same_as<L, Quantity> || std::same_as<L, time::DateTime> || std::same_as<L, std::nullptr_t>;

/// @brief Satisfied by a C++ value a builder writes as a document constant: a scalar, a list of scalars, or a
///        `ui::Value`.
template <typename L>
concept Literal =
    ScalarLiteral<L> || std::same_as<L, Value> || (IsVector<L>::value && ScalarLiteral<typename L::value_type>);

/// @brief The value type a constant stands for.
/// @tparam L The C++ type of the constant.
template <typename L>
struct LiteralOf {
    /// @brief The constant's own type.
    using type = L;
};

/// @brief Text is a `std::string`.
/// @tparam N The literal's size.
template <std::size_t N>
// NOLINTNEXTLINE(modernize-avoid-c-arrays, cppcoreguidelines-avoid-c-arrays): a string literal's own type.
struct LiteralOf<char[N]> {
    /// @brief `std::string`.
    using type = std::string;
};

/// @brief A C string is a `std::string`.
template <>
struct LiteralOf<char const*> {
    /// @brief `std::string`.
    using type = std::string;
};

/// @brief A string view is a `std::string`.
template <>
struct LiteralOf<std::string_view> {
    /// @brief `std::string`.
    using type = std::string;
};

/// @brief The value type a constant stands for.
/// @tparam L The C++ type of the constant.
template <typename L>
using LiteralT = LiteralOf<std::remove_cvref_t<L>>::type;

/// @brief The value type of an operand: a handle's value type, or the type its constant stands for.
/// @tparam X The operand's C++ type.
template <typename X>
struct ValueOf {
    /// @brief The constant's value type.
    using type = LiteralT<X>;
};

/// @brief A handle's value type.
/// @tparam T The value type.
template <typename T>
struct ValueOf<Handle<T>> {
    /// @brief The handle's value type.
    using type = T;
};

/// @brief Satisfied by an operand of an expression operator: a handle or a constant.
template <typename X>
concept Operand = IsHandle<X>::value || Literal<X>;

/// @brief Satisfied when two operands are operands and at least one is a handle, so the builders' operators never
///        apply to two plain C++ values.
template <typename L, typename R>
concept HandleOperands = Operand<L> && Operand<R> && (IsHandle<L>::value || IsHandle<R>::value);

/// @brief The value type of an arithmetic expression: the left handle's, else the right's.
/// @tparam L The left operand's C++ type.
/// @tparam R The right operand's C++ type.
template <typename L, typename R>
using ArithmeticT = std::conditional_t<IsHandle<L>::value, typename ValueOf<L>::type, typename ValueOf<R>::type>;

/// @brief A C++ integer as a document integer, which is 64-bit signed.
/// @tparam I The integer's type.
/// @param integer The integer.
/// @return The integer.
/// @throws AuthoringError when @p integer is outside `std::int64_t`.
template <std::integral I>
[[nodiscard]] std::int64_t documentInteger(I integer) {
    if (!std::in_range<std::int64_t>(integer)) {
        throw AuthoringError{"the integer " + std::to_string(integer) + " is outside a document's 64-bit range"};
    }
    return static_cast<std::int64_t>(integer);
}

/// @brief A C++ scalar as a document value.
/// @tparam L The scalar's type.
/// @param literal The scalar.
/// @return The value.
/// @throws AuthoringError when @p literal is an integer outside `std::int64_t`.
template <typename L>
[[nodiscard]] Value scalarValue(L const& literal) {
    if constexpr (std::same_as<L, bool> || std::same_as<L, Decimal> || std::same_as<L, Quantity> ||
                  std::same_as<L, time::DateTime> || std::same_as<L, std::nullptr_t>) {
        return Value{literal};
    } else if constexpr (std::same_as<L, math::Rational>) {
        return Value{Decimal{literal}};
    } else if constexpr (std::integral<L>) {
        return Value{documentInteger(literal)};
    } else {
        return Value{std::string{std::string_view{literal}}};
    }
}

/// @brief A C++ constant as a document value.
/// @tparam L The constant's type.
/// @param literal The constant.
/// @return The value.
template <typename L>
[[nodiscard]] Value literalValue(L const& literal) {
    if constexpr (std::same_as<L, Value>) {
        return literal;
    } else if constexpr (IsVector<L>::value) {
        ValueList items;
        items.reserve(literal.size());
        for (auto const& item : literal) {
            items.push_back(scalarValue(item));
        }
        return Value{std::move(items)};
    } else {
        return scalarValue(literal);
    }
}

/// @brief Sets a member of a JSON object, replacing one of the same name and keeping the order of the others.
/// @param object The object.
/// @param key    The member's name.
/// @param value  The member's value.
inline void put(Json& object, std::string_view key, Json value) {
    std::get<Json::object_t>(object.data).insert_or_assign(std::string{key}, std::move(value));
}

/// @brief Sets a member of a JSON object to another object, unless that one is empty.
/// @param object  The object.
/// @param key     The member's name.
/// @param section The value; an empty object is left out.
inline void putSection(Json& object, std::string_view key, Json const& section) {
    if (!std::get<Json::object_t>(section.data).empty()) {
        put(object, key, section);
    }
}

/// @brief How many members a JSON object has.
/// @param object The object.
/// @return The count.
[[nodiscard]] inline std::size_t members(Json const& object) { return std::get<Json::object_t>(object.data).size(); }

/// @brief A document value as a constant expression: a scalar as itself, a list, record, decimal or quantity
///        wrapped in `{"lit": v}`, and a timestamp or a list of them, whose JSON is text, with the type it is read
///        `as`.
/// @param value The value.
/// @return The expression's JSON.
[[nodiscard]] inline Json constant(Value const& value) {
    Json json = valueToJson(value);
    ValueList const* const items = value.asList();
    bool const instants = items != nullptr && !items->empty() &&
                          std::ranges::all_of(*items, [](Value const& item) { return item.asTimestamp() != nullptr; });
    if (instants || value.asTimestamp() != nullptr) {
        Json typed = Json::object_t{};
        detail::put(typed, "lit", std::move(json));
        detail::put(typed, "as", std::string{instants ? "list<timestamp>" : "timestamp"});
        return typed;
    }
    if (std::holds_alternative<Json::object_t>(json.data) || std::holds_alternative<Json::array_t>(json.data)) {
        Json wrapped = Json::object_t{};
        detail::put(wrapped, "lit", std::move(json));
        return wrapped;
    }
    return json;
}

/// @brief A one-key JSON object.
/// @param key   The key.
/// @param value The value.
/// @return `{key: value}`.
[[nodiscard]] inline Json single(std::string_view key, Json value) {
    Json json = Json::object_t{};
    detail::put(json, key, std::move(value));
    return json;
}

/// @brief An alignment's document name.
/// @param align The alignment.
/// @return `start`, `center`, `end` or `stretch`.
[[nodiscard]] inline std::string alignName(Align align) {
    static constexpr std::array<char const*, 4> kNames = {"stretch", "start", "center", "end"};
    return kNames.at(static_cast<std::size_t>(align));
}

/// @brief A text alignment's document name.
/// @param align The alignment.
/// @return `start`, `center` or `end`.
[[nodiscard]] inline std::string textAlignName(TextAlign align) {
    static constexpr std::array<char const*, 3> kNames = {"start", "center", "end"};
    return kNames.at(static_cast<std::size_t>(align));
}

/// @brief A justification's document name.
/// @param justify The justification.
/// @return `start`, `center`, `end` or `between`.
[[nodiscard]] inline std::string justifyName(Justify justify) {
    static constexpr std::array<char const*, 4> kNames = {"start", "center", "end", "between"};
    return kNames.at(static_cast<std::size_t>(justify));
}

/// @brief The value of a constant expression, as `constant` writes one.
/// @param expression The expression's JSON.
/// @return A scalar as itself, the inside of `{"lit": v}`; `nullopt` for an expression that is not a constant.
[[nodiscard]] inline std::optional<Json> literalOf(Json const& expression) {
    if (auto const* const object = std::get_if<Json::object_t>(&expression.data)) {
        auto const* const found = object->find("lit");
        if (object->size() == 1 && found != object->end()) {
            return found->second;
        }
        return std::nullopt;
    }
    if (std::holds_alternative<Json::array_t>(expression.data)) {
        return std::nullopt;
    }
    return expression;
}

/// @brief A call of an `expr/1` library function.
/// @param function The function's name.
/// @param args     The argument expressions.
/// @return `{"fn": function, "args": [...]}`.
[[nodiscard]] inline Json call(std::string_view function, std::vector<Json> args) {
    Json json = Json::object_t{};
    detail::put(json, "fn", std::string{function});
    detail::put(json, "args",
                Json::array_t(std::make_move_iterator(args.begin()), std::make_move_iterator(args.end())));
    return json;
}

/// @brief The dotted path a named read reads, when the expression is one.
/// @param json The expression.
/// @return The form (`ref` or `row`) and its path, or nothing for any other expression.
[[nodiscard]] inline std::optional<std::pair<std::string, std::string>> namedRead(Json const& json) {
    auto const* const object = std::get_if<Json::object_t>(&json.data);
    if (object == nullptr || object->size() != 1) {
        return std::nullopt;
    }
    auto const& [form, path] = *object->begin();
    auto const* const text = std::get_if<std::string>(&path.data);
    if (text == nullptr || (form != "ref" && form != "row")) {
        return std::nullopt;
    }
    return std::pair{form, *text};
}

/// @brief A field read out of a value: the named read's own path extended, a `get`'s path extended, or a `get` of
///        any other expression.
/// @param json  The value's expression.
/// @param field The field, or a dotted path.
/// @return The read of `path.field`, `{"ref": ...}` or `{"row": ...}` below a name and `{"get": e, "path": ...}`
///         below a computed value.
[[nodiscard]] inline Json fieldOf(Json const& json, std::string_view field) {
    if (auto read = namedRead(json)) {
        std::string path = read->second;
        if (!path.empty()) {
            path += '.';
        }
        path += field;
        return single(read->first, std::move(path));
    }
    auto const* const object = std::get_if<Json::object_t>(&json.data);
    if (object != nullptr && object->size() == 2) {
        auto const* const source = object->find("get");
        auto const* const path = object->find("path");
        std::string const* const text = path == object->end() ? nullptr : std::get_if<std::string>(&path->second.data);
        if (source != object->end() && text != nullptr) {
            Json extended = Json::object_t{};
            put(extended, "get", source->second);
            put(extended, "path", *text + "." + std::string{field});
            return extended;
        }
    }
    Json read = Json::object_t{};
    put(read, "get", json);
    put(read, "path", std::string{field});
    return read;
}

/// @brief The name a named read reads.
/// @param json The expression.
/// @param what What the name is for, for the error.
/// @return The `ref` path.
/// @throws AuthoringError when @p json is not a `ref`.
[[nodiscard]] inline std::string refPath(Json const& json, std::string_view what) {
    auto read = namedRead(json);
    if (!read || read->first != "ref") {
        throw AuthoringError{std::string{what} + " names a state, an element or a declared value"};
    }
    return read->second;
}

/// @brief The reflected name of a data member, found by its address in a value-initialised object of its class.
/// @tparam Class  The class; glaze reflects it.
/// @tparam Member The member's type.
/// @param member The member.
/// @return The name the member has in the class's JSON.
/// @throws AuthoringError when the member is not one glaze reflects.
template <typename Class, typename Member>
[[nodiscard]] std::string memberName(Member Class::* member) {
    Class const probe{};
    void const* const target = std::addressof(probe.*member);
    std::string found;
    [&]<std::size_t... Index>(std::index_sequence<Index...>) {
        auto visit = [&]<std::size_t I>() {
            decltype(auto) value = morph::detail::reflectedMember<I>(probe);
            if constexpr (std::is_reference_v<decltype(value)>) {
                if (static_cast<void const*>(std::addressof(value)) == target) {
                    found = std::string{glz::reflect<Class>::keys.at(I)};
                }
            }
        };
        (visit.template operator()<Index>(), ...);
    }(std::make_index_sequence<glz::reflect<Class>::size>{});
    if (found.empty()) {
        throw AuthoringError{"a member pointer names a member its class's JSON does not have"};
    }
    return found;
}

}  // namespace detail

/// @brief An expression of a document, typed by the C++ value it evaluates to (spec 5 §11).
///
/// A handle is a JSON expression tree. Operators build calls of the `expr/1` library: `a + b` is `add`, `a < b`
/// is `lt`, `a && b` is `and`, `!a` is `not`; `at` reads a field by member pointer, and `orElse` is `coalesce`. A
/// default-constructed handle is absent: a builder leaves out the key it would fill.
/// @tparam T The C++ type of the value, `Any` when the screen cannot know it.
template <typename T = Any>
class Handle {
public:
    /// @brief The C++ type of the value.
    using ValueType = T;

    /// @brief An absent handle.
    Handle() = default;

    /// @brief A constant.
    /// @tparam L The constant's C++ type, which must be able to stand for `T`.
    /// @param literal The constant.
    template <typename L>
        requires detail::Literal<std::remove_cvref_t<L>> && (detail::assignable<detail::LiteralT<L>, T>())
    Handle(L const& literal)  // NOLINT(google-explicit-constructor, hicpp-explicit-conversions)
        : _json{std::make_shared<Json const>(detail::constant(detail::literalValue(normalise(literal))))} {}

    /// @brief A handle of another value type that can stand for this one.
    /// @tparam U The other value type.
    /// @param other The handle.
    template <typename U>
        requires(!std::same_as<U, T>) && (detail::assignable<U, T>())
    Handle(Handle<U> const& other)  // NOLINT(google-explicit-constructor, hicpp-explicit-conversions)
        : _json{other._json} {}

    /// @brief A handle over an expression's JSON, for a form no builder spells.
    /// @param json The expression.
    /// @return The handle.
    [[nodiscard]] static Handle raw(Json json) {
        Handle out;
        out._json = std::make_shared<Json const>(std::move(json));
        return out;
    }

    /// @brief Whether the handle holds an expression.
    /// @return False for a default-constructed handle.
    [[nodiscard]] bool present() const noexcept { return _json != nullptr; }

    /// @brief The expression's JSON.
    /// @return The JSON.
    /// @throws AuthoringError when the handle is absent.
    [[nodiscard]] Json const& json() const {
        if (_json == nullptr) {
            throw AuthoringError{"an absent expression is used as an operand"};
        }
        return *_json;
    }

    /// @brief A field of the value, by member pointer: a renamed field is a compile error.
    /// @tparam Class  The class of the member, the value's type.
    /// @tparam Member The member's type.
    /// @param member The member.
    /// @return The field read: below a name, the name's path extended; below a computed value, a `get`.
    template <typename Class, typename Member>
        requires std::same_as<T, Any> || std::same_as<detail::UnwrappedT<T>, Class>
    [[nodiscard]] Handle<Member> at(Member Class::* member) const {
        return Handle<Member>::raw(detail::fieldOf(json(), detail::memberName(member)));
    }

    /// @brief A field of the value, by name.
    /// @param field The field, or a dotted path.
    /// @return The field read: below a name, the name's path extended; below a computed value, a `get`.
    [[nodiscard]] Handle<Any> at(std::string_view field) const {
        return Handle<Any>::raw(detail::fieldOf(json(), field));
    }

    /// @brief The value, or a fallback when it is `null`.
    /// @param fallback The fallback.
    /// @return `coalesce(this, fallback)`.
    [[nodiscard]] Handle orElse(Handle const& fallback) const {
        return raw(detail::call("coalesce", {json(), fallback.json()}));
    }

private:
    template <typename U>
    friend class Handle;

    template <typename L>
    [[nodiscard]] static auto normalise(L const& literal) {
        if constexpr (std::convertible_to<L const&, std::string_view> && !std::same_as<L, std::nullptr_t>) {
            return std::string{std::string_view{literal}};
        } else {
            return literal;
        }
    }

    std::shared_ptr<Json const> _json;
};

/// @brief An expression whose value type is not tracked: the type of every node property.
using AnyHandle = Handle<Any>;

namespace detail {

/// @brief An operand's JSON.
/// @tparam X The operand's C++ type.
/// @param operand The operand.
/// @return The JSON.
template <typename X>
[[nodiscard]] Json operandJson(X const& operand) {
    if constexpr (IsHandle<X>::value) {
        return operand.json();
    } else {
        return Handle<LiteralT<X>>{operand}.json();
    }
}

/// @brief A two-operand call.
/// @tparam Result The result's value type.
/// @tparam L      The left operand's C++ type.
/// @tparam R      The right operand's C++ type.
/// @param function The library function.
/// @param lhs      The left operand.
/// @param rhs      The right operand.
/// @return The call.
template <typename Result, typename L, typename R>
[[nodiscard]] Handle<Result> binary(std::string_view function, L const& lhs, R const& rhs) {
    return Handle<Result>::raw(call(function, {operandJson(lhs), operandJson(rhs)}));
}

}  // namespace detail

/// @brief `add`.
/// @tparam L The left operand's C++ type.
/// @tparam R The right operand's C++ type.
/// @param lhs The left operand.
/// @param rhs The right operand.
/// @return The sum.
template <typename L, typename R>
    requires detail::HandleOperands<L, R>
[[nodiscard]] Handle<detail::ArithmeticT<L, R>> operator+(L const& lhs, R const& rhs) {
    return detail::binary<detail::ArithmeticT<L, R>>("add", lhs, rhs);
}

/// @brief `sub`.
/// @tparam L The left operand's C++ type.
/// @tparam R The right operand's C++ type.
/// @param lhs The left operand.
/// @param rhs The right operand.
/// @return The difference.
template <typename L, typename R>
    requires detail::HandleOperands<L, R>
[[nodiscard]] Handle<detail::ArithmeticT<L, R>> operator-(L const& lhs, R const& rhs) {
    return detail::binary<detail::ArithmeticT<L, R>>("sub", lhs, rhs);
}

/// @brief `mul`.
/// @tparam L The left operand's C++ type.
/// @tparam R The right operand's C++ type.
/// @param lhs The left operand.
/// @param rhs The right operand.
/// @return The product.
template <typename L, typename R>
    requires detail::HandleOperands<L, R>
[[nodiscard]] Handle<detail::ArithmeticT<L, R>> operator*(L const& lhs, R const& rhs) {
    return detail::binary<detail::ArithmeticT<L, R>>("mul", lhs, rhs);
}

/// @brief `div`.
/// @tparam L The left operand's C++ type.
/// @tparam R The right operand's C++ type.
/// @param lhs The left operand.
/// @param rhs The right operand.
/// @return The exact quotient.
template <typename L, typename R>
    requires detail::HandleOperands<L, R>
[[nodiscard]] Handle<detail::ArithmeticT<L, R>> operator/(L const& lhs, R const& rhs) {
    return detail::binary<detail::ArithmeticT<L, R>>("div", lhs, rhs);
}

/// @brief `lt`.
/// @tparam L The left operand's C++ type.
/// @tparam R The right operand's C++ type.
/// @param lhs The left operand.
/// @param rhs The right operand.
/// @return Whether the left is less.
template <typename L, typename R>
    requires detail::HandleOperands<L, R>
[[nodiscard]] Handle<bool> operator<(L const& lhs, R const& rhs) {
    return detail::binary<bool>("lt", lhs, rhs);
}

/// @brief `le`.
/// @tparam L The left operand's C++ type.
/// @tparam R The right operand's C++ type.
/// @param lhs The left operand.
/// @param rhs The right operand.
/// @return Whether the left is less or equal.
template <typename L, typename R>
    requires detail::HandleOperands<L, R>
[[nodiscard]] Handle<bool> operator<=(L const& lhs, R const& rhs) {
    return detail::binary<bool>("le", lhs, rhs);
}

/// @brief `gt`.
/// @tparam L The left operand's C++ type.
/// @tparam R The right operand's C++ type.
/// @param lhs The left operand.
/// @param rhs The right operand.
/// @return Whether the left is greater.
template <typename L, typename R>
    requires detail::HandleOperands<L, R>
[[nodiscard]] Handle<bool> operator>(L const& lhs, R const& rhs) {
    return detail::binary<bool>("gt", lhs, rhs);
}

/// @brief `ge`.
/// @tparam L The left operand's C++ type.
/// @tparam R The right operand's C++ type.
/// @param lhs The left operand.
/// @param rhs The right operand.
/// @return Whether the left is greater or equal.
template <typename L, typename R>
    requires detail::HandleOperands<L, R>
[[nodiscard]] Handle<bool> operator>=(L const& lhs, R const& rhs) {
    return detail::binary<bool>("ge", lhs, rhs);
}

/// @brief `and`, with Kleene's three-valued logic. Both operands are written: a document has no short circuit.
/// @tparam L The left operand's C++ type.
/// @tparam R The right operand's C++ type.
/// @param lhs The left operand.
/// @param rhs The right operand.
/// @return The conjunction.
template <typename L, typename R>
    requires detail::HandleOperands<L, R>
[[nodiscard]] Handle<bool> operator&&(L const& lhs, R const& rhs) {
    return detail::binary<bool>("and", lhs, rhs);
}

/// @brief `or`, with Kleene's three-valued logic.
/// @tparam L The left operand's C++ type.
/// @tparam R The right operand's C++ type.
/// @param lhs The left operand.
/// @param rhs The right operand.
/// @return The disjunction.
template <typename L, typename R>
    requires detail::HandleOperands<L, R>
[[nodiscard]] Handle<bool> operator||(L const& lhs, R const& rhs) {
    return detail::binary<bool>("or", lhs, rhs);
}

/// @brief `not`.
/// @tparam T The operand's value type.
/// @param operand The operand.
/// @return The negation.
template <typename T>
[[nodiscard]] Handle<bool> operator!(Handle<T> const& operand) {
    return Handle<bool>::raw(detail::call("not", {operand.json()}));
}

/// @brief `neg`.
/// @tparam T The operand's value type.
/// @param operand The operand.
/// @return The negated number.
template <typename T>
[[nodiscard]] Handle<T> operator-(Handle<T> const& operand) {
    return Handle<T>::raw(detail::call("neg", {operand.json()}));
}

/// @brief `eq`: equality of magnitude. A function, not `==`: an `==` that returns an expression rather than a
///        `bool` breaks the comparisons C++ rewrites from it.
/// @tparam L The left operand's C++ type.
/// @tparam R The right operand's C++ type.
/// @param lhs The left operand.
/// @param rhs The right operand.
/// @return Whether they are equal.
template <typename L, typename R>
    requires detail::HandleOperands<L, R>
[[nodiscard]] Handle<bool> eq(L const& lhs, R const& rhs) {
    return detail::binary<bool>("eq", lhs, rhs);
}

/// @brief `ne`.
/// @tparam L The left operand's C++ type.
/// @tparam R The right operand's C++ type.
/// @param lhs The left operand.
/// @param rhs The right operand.
/// @return Whether they differ.
template <typename L, typename R>
    requires detail::HandleOperands<L, R>
[[nodiscard]] Handle<bool> ne(L const& lhs, R const& rhs) {
    return detail::binary<bool>("ne", lhs, rhs);
}

/// @brief A call of any `expr/1` library function, for the functions without a builder of their own.
/// @tparam R The result's value type.
/// @param function The function's name.
/// @param args     The arguments.
/// @return The call.
template <typename R = Any>
[[nodiscard]] Handle<R> call(std::string_view function, std::vector<AnyHandle> const& args) {
    std::vector<Json> json;
    json.reserve(args.size());
    for (AnyHandle const& arg : args) {
        json.push_back(arg.json());
    }
    return Handle<R>::raw(detail::call(function, std::move(json)));
}

/// @brief `engaged`: whether a value is not `null`.
/// @param value The value.
/// @return The test.
[[nodiscard]] inline Handle<bool> engaged(AnyHandle const& value) { return call<bool>("engaged", {value}); }

/// @brief `coalesce`: the first value that is not `null`.
/// @param values The candidates, in order.
/// @return The call.
[[nodiscard]] inline AnyHandle coalesce(std::vector<AnyHandle> const& values) { return call("coalesce", values); }

/// @brief `concat`.
/// @param parts The strings.
/// @return The joined string.
[[nodiscard]] inline Handle<std::string> concat(std::vector<AnyHandle> const& parts) {
    return call<std::string>("concat", parts);
}

/// @brief `format`: a template with `{0}`, `{1}`, … placeholders.
/// @param pattern The template.
/// @param args    The values for the placeholders.
/// @return The formatted string.
[[nodiscard]] inline Handle<std::string> format(AnyHandle const& pattern, std::vector<AnyHandle> args) {
    std::vector<AnyHandle> operands;
    operands.reserve(args.size() + 1);
    operands.push_back(pattern);
    std::ranges::move(args, std::back_inserter(operands));
    return call<std::string>("format", operands);
}

/// @brief `concatLists`: the lists, one after another; `null` while any of them is `null`.
/// @param lists The lists, in order.
/// @return The joined list.
[[nodiscard]] inline AnyHandle concatLists(std::vector<AnyHandle> const& lists) { return call("concatLists", lists); }

/// @brief `concatLists` of lists of one element type.
/// @tparam T The element type.
/// @param lists The lists, in order.
/// @return The joined list.
template <typename T>
[[nodiscard]] Handle<std::vector<T>> concatLists(std::vector<Handle<std::vector<T>>> const& lists) {
    std::vector<Json> json;
    json.reserve(lists.size());
    for (Handle<std::vector<T>> const& list : lists) {
        json.push_back(list.json());
    }
    return Handle<std::vector<T>>::raw(detail::call("concatLists", std::move(json)));
}

/// @brief `count`: a list's length.
/// @param list The list.
/// @return The count.
[[nodiscard]] inline Handle<std::int64_t> count(AnyHandle const& list) { return call<std::int64_t>("count", {list}); }

/// @brief `sum` of a list of numbers.
/// @param list The list.
/// @return The exact sum.
[[nodiscard]] inline AnyHandle sum(AnyHandle const& list) { return call("sum", {list}); }

/// @brief `includes`: whether a list holds a value.
/// @param list  The list.
/// @param value The value.
/// @return The test.
[[nodiscard]] inline Handle<bool> includes(AnyHandle const& list, AnyHandle const& value) {
    return call<bool>("includes", {list, value});
}

/// @brief `isEmpty`: an empty string or list.
/// @param value The string or list.
/// @return The test.
[[nodiscard]] inline Handle<bool> isEmpty(AnyHandle const& value) { return call<bool>("isEmpty", {value}); }

/// @brief How a function that rounds breaks a tie.
enum class Rounding : std::uint8_t {
    HalfEven,  ///< `"halfEven"`: to the even neighbour, `0.125 -> 0.12`; the default, written as no mode.
    HalfUp,    ///< `"halfUp"`: away from zero, `0.125 -> 0.13`, `-0.125 -> -0.13`, the pharmacopoeial rule.
};

namespace detail {

/// @brief A rounding call's arguments, with the mode written only when it is not the default.
/// @param value  The number.
/// @param places The places.
/// @param mode   The tie-breaking rule.
/// @return The arguments.
[[nodiscard]] inline std::vector<AnyHandle> roundingArgs(AnyHandle const& value, std::int64_t places, Rounding mode) {
    std::vector<AnyHandle> args{value, places};
    if (mode == Rounding::HalfUp) {
        args.emplace_back(std::string{"halfUp"});
    }
    return args;
}

}  // namespace detail

/// @brief `round(x, dp, mode?)`: the number rounded once at @p places.
/// @param value  The number.
/// @param places The places, 0 to 18.
/// @param mode   The tie-breaking rule; half to even unless given.
/// @return The rounded number.
[[nodiscard]] inline AnyHandle round(AnyHandle const& value, std::int64_t places, Rounding mode = Rounding::HalfEven) {
    return call("round", detail::roundingArgs(value, places, mode));
}

/// @brief `decimal(x, dp, mode?)`: the number shown at @p places, rounded once.
/// @param value  The number.
/// @param places The places, 0 to 18.
/// @param mode   The tie-breaking rule; half to even unless given.
/// @return The text.
[[nodiscard]] inline Handle<std::string> decimal(AnyHandle const& value, std::int64_t places,
                                                 Rounding mode = Rounding::HalfEven) {
    return call<std::string>("decimal", detail::roundingArgs(value, places, mode));
}

/// @brief `abs(x)`: a number's magnitude, of the same kind, places and unit.
/// @param value The number or quantity.
/// @return The magnitude.
[[nodiscard]] inline AnyHandle abs(AnyHandle const& value) { return call("abs", {value}); }

/// @brief `sqrt(x, dp, mode?)`: the square root of a plain number of 0 or more, exact until it is rounded once at
/// @p places.
/// @param value  The number.
/// @param places The places of the result, 0 to 18.
/// @param mode   The tie-breaking rule; half to even unless given.
/// @return The root, a decimal at @p places.
[[nodiscard]] inline AnyHandle sqrt(AnyHandle const& value, std::int64_t places, Rounding mode = Rounding::HalfEven) {
    return call("sqrt", detail::roundingArgs(value, places, mode));
}

/// @brief `stdev(list, dp, mode?)`: the sample standard deviation (n - 1) of numbers, or of quantities in the first
/// element's unit, rounded once at @p places; `null` for fewer than two values.
/// @param list   The values.
/// @param places The places of the result, 0 to 18.
/// @param mode   The tie-breaking rule; half to even unless given.
/// @return The standard deviation, a decimal or a quantity.
[[nodiscard]] inline AnyHandle stdev(AnyHandle const& list, std::int64_t places, Rounding mode = Rounding::HalfEven) {
    return call("stdev", detail::roundingArgs(list, places, mode));
}

/// @brief `rsd(list, dp, mode?)`: the relative standard deviation in percent, 100 * SD / |mean|, rounded once at
/// @p places; `null` for fewer than two values.
/// @param list   The values.
/// @param places The places of the result, 0 to 18.
/// @param mode   The tie-breaking rule; half to even unless given.
/// @return The RSD, a plain decimal.
[[nodiscard]] inline AnyHandle rsd(AnyHandle const& list, std::int64_t places, Rounding mode = Rounding::HalfEven) {
    return call("rsd", detail::roundingArgs(list, places, mode));
}

/// @brief The unit `dateAdd` adds.
enum class DateUnit : std::uint8_t {
    Days,     ///< `"days"`: calendar days on a date, 24 hours on an instant.
    Weeks,    ///< `"weeks"`: seven days.
    Months,   ///< `"months"`: calendar months, the day clamped to the month's last.
    Years,    ///< `"years"`: twelve months.
    Hours,    ///< `"hours"`: exact hours, on an instant only.
    Minutes,  ///< `"minutes"`: exact minutes, on an instant only.
};

/// @brief `dateAdd(value, amount, unit)`: a date or an instant moved by whole units, in the value's own form.
/// @param value  A `yyyy-MM-dd` date, a timestamp or ISO date-time text.
/// @param amount The amount, an `int`; negative to go back.
/// @param unit   The unit.
/// @return The moved date or instant.
[[nodiscard]] inline AnyHandle dateAdd(AnyHandle const& value, Handle<std::int64_t> const& amount, DateUnit unit) {
    constexpr std::array<std::string_view, 6> kNames = {"days", "weeks", "months", "years", "hours", "minutes"};
    return call("dateAdd", {value, amount, std::string{kNames.at(static_cast<std::size_t>(unit))}});
}

/// @brief `dateRange(first, last)`: two days as one span in the shortest unambiguous form, such as `20–24 Oct 2026`.
/// @param first The first day: a `yyyy-MM-dd` date, a timestamp or ISO date-time text.
/// @param last  The last day, read as @p first is.
/// @return The span's text; `null` when either end is not given.
[[nodiscard]] inline AnyHandle dateRange(AnyHandle const& first, AnyHandle const& last) {
    return call("dateRange", {first, last});
}

/// @brief `parseDecimal(text)`: typed text, in the client's locale, as an exact decimal; `null` while it does not
/// spell one.
/// @param text The text, typically a text input's `event`.
/// @return The decimal, at the places typed.
[[nodiscard]] inline AnyHandle parseDecimal(AnyHandle const& text) { return call("parseDecimal", {text}); }

/// @brief `parseDecimal(text, dp)`: typed text as an exact decimal at @p places; `null` while it does not spell one,
/// or when it has more fraction digits than @p places.
/// @param text   The text, typically a text input's `event`.
/// @param places The places, 0 to 18.
/// @return The decimal.
[[nodiscard]] inline AnyHandle parseDecimal(AnyHandle const& text, std::int64_t places) {
    return call("parseDecimal", {text, places});
}

/// @brief `quantity(x)`: a quantity for display in its own unit.
/// @param value The quantity.
/// @return The text.
[[nodiscard]] inline Handle<std::string> quantity(AnyHandle const& value) {
    return call<std::string>("quantity", {value});
}

/// @brief `quantity(x, unit)`: a quantity for display in another unit.
/// @param value The quantity.
/// @param unit  The display unit.
/// @return The text.
[[nodiscard]] inline Handle<std::string> quantity(AnyHandle const& value, AnyHandle const& unit) {
    return call<std::string>("quantity", {value, unit});
}

/// @brief `t(key, fallback, args)`: a translated MessageFormat 2 message.
/// @param key      The catalogue key.
/// @param fallback The pattern shown when the catalogue has none.
/// @param args     The named arguments.
/// @return The `{"t": ...}` form.
[[nodiscard]] inline Handle<std::string> t(std::string const& key, std::string const& fallback,
                                           std::vector<std::pair<std::string, AnyHandle>> const& args = {}) {
    Json json = Json::object_t{};
    detail::put(json, "t", key);
    detail::put(json, "fallback", fallback);
    if (!args.empty()) {
        Json record = Json::object_t{};
        for (auto const& [name, value] : args) {
            detail::put(record, name, value.json());
        }
        detail::put(json, "args", std::move(record));
    }
    return Handle<std::string>::raw(std::move(json));
}

/// @brief `tAt(key, fallback, args)`: a translated message whose key is known only at run time.
/// @param key      An expression evaluating to the catalogue key.
/// @param fallback The pattern shown when the catalogue has none.
/// @param args     An expression evaluating to a list of `{name, value}` records, which become the message's named
///                 arguments; a value is shown as text, or formatted as a number by a `:number` placeholder
///                 when it is a plain numeric literal.
/// @return The `{"t": {"expr": key}, ...}` form.
[[nodiscard]] inline Handle<std::string> tAt(AnyHandle const& key, std::string const& fallback,
                                             AnyHandle const& args) {
    Json json = Json::object_t{};
    detail::put(json, "t", detail::single("expr", key.json()));
    detail::put(json, "fallback", fallback);
    detail::put(json, "args", detail::single("expr", args.json()));
    return Handle<std::string>::raw(std::move(json));
}

/// @brief `refusalText(refusal)`: the words for an action refusal, from the catalogue in the user's locale.
///
/// The catalogue's message for the refusal's code, else the first of the code's class sentences (`a.b.generic`, then
/// `a.generic` for `a.b.c`), else the interpreter's built-in sentence. The exception's message is never shown.
/// @param refusal A mutation's or a query's `refusal()`.
/// @return The `refusalText` call; `null` while @p refusal is.
[[nodiscard]] inline Handle<std::string> refusalText(AnyHandle const& refusal) {
    return call<std::string>("refusalText", {refusal});
}

/// @brief `{"if": [c, a, b]}`: a choice between two values.
/// @tparam T The value type of the branches.
/// @param condition The condition.
/// @param then      The value when it is true.
/// @param otherwise The value otherwise.
/// @return The choice.
template <typename T>
[[nodiscard]] Handle<T> cond(Handle<bool> const& condition, Handle<T> const& then, Handle<T> const& otherwise) {
    Json json = Json::object_t{};
    detail::put(json, "if", Json::array_t{condition.json(), then.json(), otherwise.json()});
    return Handle<T>::raw(std::move(json));
}

/// @brief `{"if": [c1, a1, c2, a2, ..., b]}`: the value of the first condition that is true.
/// @tparam T The value type of the branches.
/// @param branches  The conditions, in the order they are tried, each with its value; at least one.
/// @param otherwise The value when none is true.
/// @return The choice.
/// @throws AuthoringError when @p branches is empty.
template <typename T>
[[nodiscard]] Handle<T> cond(std::vector<std::pair<Handle<bool>, Handle<T>>> const& branches,
                             Handle<T> const& otherwise) {
    if (branches.empty()) {
        throw AuthoringError{"`cond` needs a condition"};
    }
    Json::array_t operands;
    operands.reserve((branches.size() * 2) + 1);
    for (auto const& [condition, then] : branches) {
        operands.push_back(condition.json());
        operands.push_back(then.json());
    }
    operands.push_back(otherwise.json());
    Json json = Json::object_t{};
    detail::put(json, "if", std::move(operands));
    return Handle<T>::raw(std::move(json));
}

/// @brief `{"obj": {...}}`: a record built from expressions.
/// @param fields The fields, in order.
/// @return The record.
[[nodiscard]] inline AnyHandle obj(std::vector<std::pair<std::string, AnyHandle>> const& fields) {
    Json record = Json::object_t{};
    for (auto const& [name, value] : fields) {
        detail::put(record, name, value.json());
    }
    return AnyHandle::raw(detail::single("obj", std::move(record)));
}

/// @brief The content sizing, `"content"`: as much as the content needs.
/// @return The sizing, a constant the loader checks.
[[nodiscard]] inline AnyHandle content() { return AnyHandle{std::string{"content"}}; }

/// @brief A fixed sizing, `{"lit": {"fixed": units}}`.
/// @param units The size in backend units, 0 or more.
/// @return The sizing, a constant the loader checks.
[[nodiscard]] inline AnyHandle fixed(int units) {
    return AnyHandle::raw(detail::constant(Value{ValueRecord{{"fixed", Value{std::int64_t{units}}}}}));
}

/// @brief A stretch sizing, `{"lit": {"stretch": weight}}`: a share of the leftover space.
/// @param weight The share's weight, 1 or more.
/// @return The sizing, a constant the loader checks.
[[nodiscard]] inline AnyHandle stretch(int weight = 1) {
    return AnyHandle::raw(detail::constant(Value{ValueRecord{{"stretch", Value{std::int64_t{weight}}}}}));
}

/// @brief A share-of-the-row sizing, `{"lit": {"percent": n}}`: that part of the width of the row, or of the
///        horizontal splitter, the node is in. It sizes a width only; the loader refuses it as a height and anywhere
///        but a non-wrapping row's child or a horizontal splitter's pane. A pane is usually a percent with a
///        `maxWidth`.
/// @param percent The share, 1 to 100.
/// @return The sizing, a constant the loader checks.
[[nodiscard]] inline AnyHandle percent(int percent) {
    return AnyHandle::raw(detail::constant(Value{ValueRecord{{"percent", Value{std::int64_t{percent}}}}}));
}

/// @brief `{"list": [...]}`: a list built from expressions.
/// @param items The items.
/// @return The list.
[[nodiscard]] inline AnyHandle list(std::vector<AnyHandle> const& items) {
    Json::array_t array;
    array.reserve(items.size());
    for (AnyHandle const& item : items) {
        array.push_back(item.json());
    }
    return AnyHandle::raw(detail::single("list", std::move(array)));
}

/// @brief A named read, `{"ref": "name.path"}`: a param, state, `let`, query value, element value or bound name.
/// @tparam T The value type.
/// @param path The name and path.
/// @return The read.
template <typename T = Any>
[[nodiscard]] Handle<T> ref(std::string const& path) {
    return Handle<T>::raw(detail::single("ref", path));
}

/// @brief The innermost row, `{"row": ""}`.
/// @tparam T The row's type.
/// @return The read.
template <typename T = Any>
[[nodiscard]] Handle<T> row() {
    return Handle<T>::raw(detail::single("row", std::string{}));
}

/// @brief A field of the innermost row, by member pointer.
/// @tparam Class  The row type.
/// @tparam Member The member's type.
/// @param member The member.
/// @return The read.
template <typename Class, typename Member>
[[nodiscard]] Handle<Member> row(Member Class::* member) {
    return Handle<Member>::raw(detail::single("row", detail::memberName(member)));
}

/// @brief A field of the innermost row, by name.
/// @param path The field or dotted path.
/// @return The read.
[[nodiscard]] inline AnyHandle row(std::string const& path) { return AnyHandle::raw(detail::single("row", path)); }

/// @brief A comprehension over a list, `{"map": e, "as": "x", "to": e}`.
/// @tparam E The element type.
/// @param source  The list.
/// @param name    The element's name inside @p body.
/// @param body    Builds the mapped value from the element's handle.
/// @return The mapped list.
template <typename E = Any>
[[nodiscard]] AnyHandle map(AnyHandle const& source, std::string const& name,
                            std::type_identity_t<std::function<AnyHandle(Handle<E> const&)>> const& body) {
    Json json = Json::object_t{};
    detail::put(json, "map", source.json());
    detail::put(json, "as", name);
    detail::put(json, "to", body(author::ref<E>(name)).json());
    return AnyHandle::raw(std::move(json));
}

/// @brief A filter over a list, `{"filter": e, "as": "x", "where": e}`.
/// @tparam E The element type.
/// @param source The list.
/// @param name   The element's name inside @p where.
/// @param where  Builds the condition from the element's handle.
/// @return The filtered list.
template <typename E = Any>
[[nodiscard]] AnyHandle filter(AnyHandle const& source, std::string const& name,
                               std::type_identity_t<std::function<Handle<bool>(Handle<E> const&)>> const& where) {
    Json json = Json::object_t{};
    detail::put(json, "filter", source.json());
    detail::put(json, "as", name);
    detail::put(json, "where", where(author::ref<E>(name)).json());
    return AnyHandle::raw(std::move(json));
}

/// @brief `slice`: @p count elements of a list from @p start, or every element from it; past the end, none.
/// @param list  The list.
/// @param start The first element's position, from 0.
/// @param count How many; absent takes the rest.
/// @return The slice.
[[nodiscard]] inline AnyHandle slice(AnyHandle const& list, AnyHandle const& start, AnyHandle const& count = {}) {
    // push_back into a reserved vector, not a braced list: GCC 15 at -O3 misreads the list's two-element copy
    // followed by a push_back as a write past the end.
    std::vector<AnyHandle> args;
    args.reserve(3);
    args.push_back(list);
    args.push_back(start);
    if (count.present()) {
        args.push_back(count);
    }
    return call("slice", args);
}

/// @brief Which way a sort orders.
enum class SortOrder : std::uint8_t {
    Ascending,   ///< Smallest first: `"asc"`.
    Descending,  ///< Largest first: `"desc"`.
};

/// @brief A sort over a list, `{"sort": e, "as": "x", "by": e, "order": e}`: the list ordered by the value @p by
///        gives each element, strings case-folded, `null` last, equal values in their source order.
/// @tparam E The element type.
/// @param source The list.
/// @param name   The element's name inside @p orderBy.
/// @param orderBy Builds the value to order by from the element's handle.
/// @param order  `"asc"` or `"desc"`; absent sorts ascending.
/// @return The sorted list.
template <typename E = Any>
[[nodiscard]] AnyHandle sorted(AnyHandle const& source, std::string const& name,
                               std::type_identity_t<std::function<AnyHandle(Handle<E> const&)>> const& orderBy,
                               AnyHandle const& order = {}) {
    Json json = Json::object_t{};
    detail::put(json, "sort", source.json());
    detail::put(json, "as", name);
    detail::put(json, "by", orderBy(author::ref<E>(name)).json());
    if (order.present()) {
        detail::put(json, "order", order.json());
    }
    return AnyHandle::raw(std::move(json));
}

/// @brief `runs`, `{"runs": e, "as": "x", "by": e}`: the list split into runs of adjacent elements whose @p groupBy
///        values are equal, each a record `{key, count, first, last, items}`.
/// @tparam E The element type.
/// @param source  The list.
/// @param name    The element's name inside @p groupBy.
/// @param groupBy Builds the value a run shares from the element's handle.
/// @return The runs.
template <typename E = Any>
[[nodiscard]] AnyHandle runs(AnyHandle const& source, std::string const& name,
                             std::type_identity_t<std::function<AnyHandle(Handle<E> const&)>> const& groupBy) {
    Json json = Json::object_t{};
    detail::put(json, "runs", source.json());
    detail::put(json, "as", name);
    detail::put(json, "by", groupBy(author::ref<E>(name)).json());
    return AnyHandle::raw(std::move(json));
}

/// @brief One key of a table's `sort`, `{"column": id, "direction": "asc" | "desc"}`; a `list` of them, most
///        significant first, is a sort.
/// @param column The id of a sortable column.
/// @param order  The direction.
/// @return The key, a constant.
[[nodiscard]] inline AnyHandle sortKey(std::string const& column, SortOrder order = SortOrder::Ascending) {
    return AnyHandle::raw(detail::constant(
        Value{ValueRecord{{"column", Value{column}},
                          {"direction", Value{std::string{order == SortOrder::Ascending ? "asc" : "desc"}}}}}));
}

/// @brief The elements of a list whose boolean member is true.
/// @tparam Class The element type.
/// @param source The list.
/// @param member The member.
/// @return The filtered list.
template <typename Class>
[[nodiscard]] AnyHandle filter(AnyHandle const& source, bool Class::* member) {
    return filter<Class>(source, "item", [member](Handle<Class> const& item) { return item.at(member); });
}

/// @brief A client environment value, `{"env": name}`: `widthClass`, `heightClass`, `pointer`, `locale`, `platform`,
/// `online`, `backend`.
/// @param name The name.
/// @return The read.
[[nodiscard]] inline AnyHandle env(std::string const& name) { return AnyHandle::raw(detail::single("env", name)); }

/// @brief A session attribute, `{"session": name}`.
/// @param name The attribute.
/// @return The read.
[[nodiscard]] inline AnyHandle session(std::string const& name) {
    return AnyHandle::raw(detail::single("session", name));
}

/// @brief A value the application registered with the client, `{"host": name}`.
/// @param name The value's name.
/// @return The read; `null` on a client without it.
[[nodiscard]] inline AnyHandle hostValue(std::string const& name) {
    return AnyHandle::raw(detail::single("host", name));
}

/// @brief A prop of a component, inside the component's fallback.
/// @param name The prop.
/// @return `{"ref": "props.name"}`.
[[nodiscard]] inline AnyHandle prop(std::string const& name) { return author::ref("props." + name); }

/// @brief What a place gives its part, inside the part.
/// @tparam T The param's type; left out, the read is untyped.
/// @param name The param.
/// @return `{"ref": "args.name"}`.
template <typename T = Any>
[[nodiscard]] Handle<T> arg(std::string const& name) {
    return author::ref<T>("args." + name);
}

/// @brief The payload of the event whose command list runs.
/// @return `{"ref": "event"}`.
[[nodiscard]] inline AnyHandle event() { return author::ref("event"); }

/// @brief An element of the view, named by its `id`, whose live values relations read (spec 5 §6).
class Element {
public:
    /// @brief An element.
    /// @param name The element's id.
    explicit Element(std::string name) : _name{std::move(name)} {}

    /// @brief The element's id.
    /// @return The id.
    [[nodiscard]] std::string const& name() const noexcept { return _name; }

    /// @brief One of the element's values.
    /// @param value The value's name, or a dotted path such as a form field's `mass.value`.
    /// @return The read.
    [[nodiscard]] AnyHandle get(std::string const& value) const { return author::ref(_name + "." + value); }

    /// @brief An input's committed value.
    /// @return The read.
    [[nodiscard]] AnyHandle value() const { return get("value"); }

    /// @brief An input's text while it is edited.
    /// @return The read.
    [[nodiscard]] AnyHandle draft() const { return get("draft"); }

    /// @brief A checkbox's state.
    /// @return The read.
    [[nodiscard]] Handle<bool> checked() const { return author::ref<bool>(_name + ".checked"); }

    /// @brief A select's chosen key.
    /// @return The read.
    [[nodiscard]] AnyHandle selected() const { return get("selected"); }

    /// @brief A table's selection.
    /// @return The read.
    [[nodiscard]] AnyHandle selection() const { return get("selection"); }

    /// @brief Whether a dialog or drawer is open.
    /// @return The read.
    [[nodiscard]] Handle<bool> open() const { return author::ref<bool>(_name + ".open"); }

    /// @brief Whether a form, dialog or element is valid.
    /// @return The read.
    [[nodiscard]] Handle<bool> valid() const { return author::ref<bool>(_name + ".valid"); }

    /// @brief Whether a form or dialog is ready to submit.
    /// @return The read.
    [[nodiscard]] Handle<bool> ready() const { return author::ref<bool>(_name + ".ready"); }

private:
    std::string _name;
};

/// @brief An element of the view.
/// @param name The element's id.
/// @return The element.
[[nodiscard]] inline Element element(std::string name) { return Element{std::move(name)}; }

/// @brief The dialog or drawer a command list runs in, for `close`; outside every dialog and drawer, the screen.
struct Self {};

/// @brief The innermost dialog or drawer whose content holds the command list, or the screen when there is none.
inline constexpr Self self{};

/// @brief A query of a scope, without its action type: what `refetch`, `prefetch` and `optimistic` name.
class QueryRef {
public:
    /// @brief A query by name.
    /// @param name The query's name.
    explicit QueryRef(std::string name) : _name{std::move(name)} {}

    /// @brief The query's name.
    /// @return The name.
    [[nodiscard]] std::string const& name() const noexcept { return _name; }

private:
    std::string _name;
};

/// @brief A mutation of a scope, without its action type: what `signIn`, `upload` and `can` name.
class MutationRef {
public:
    /// @brief A mutation by name.
    /// @param name The mutation's name.
    explicit MutationRef(std::string name) : _name{std::move(name)} {}

    /// @brief The mutation's name.
    /// @return The name.
    [[nodiscard]] std::string const& name() const noexcept { return _name; }

private:
    std::string _name;
};

/// @brief A query declared by a scope.
/// @tparam Action The action it runs.
/// @tparam Value  The value's C++ type: the action's result for a call, the action itself for an evaluation.
// NOLINTNEXTLINE(readability-redundant-typename): MSVC needs it on a dependent default argument (C4346).
template <typename Action, typename Value = typename ::morph::model::ActionTraits<Action>::Result>
class QueryHandle {
public:
    /// @brief The value's C++ type.
    using Result = Value;

    /// @brief A query by name.
    /// @param name The query's name.
    explicit QueryHandle(std::string name) : _name{std::move(name)} {}

    /// @brief The query's name.
    /// @return The name.
    [[nodiscard]] std::string const& name() const noexcept { return _name; }

    /// @brief The query's value; the last one is kept while a refetch is in flight.
    /// @return `{"ref": name}`.
    [[nodiscard]] Handle<Result> value() const { return author::ref<Result>(_name); }

    /// @brief A field of the query's value.
    /// @tparam Class  The result type.
    /// @tparam Member The member's type.
    /// @param member The member of the result type.
    /// @return The field read.
    template <typename Class, typename Member>
        requires std::same_as<Class, detail::UnwrappedT<Result>>
    [[nodiscard]] Handle<Member> at(Member Class::* member) const {
        return value().at(member);
    }

    /// @brief Whether the query is in flight.
    /// @return `{"pending": name}`.
    [[nodiscard]] Handle<bool> pending() const { return Handle<bool>::raw(detail::single("pending", _name)); }

    /// @brief The query's error text.
    ///
    /// For an action refusal, its message. For any other failure, never the exception's text, which is logged:
    /// the catalogue's `morph.failure.generic` in the session's locale, or `This could not be completed.`.
    /// @return `{"error": name}`.
    [[nodiscard]] Handle<std::string> error() const {
        return Handle<std::string>::raw(detail::single("error", _name));
    }

    /// @brief The kind of the query's error.
    /// @return `{"errorKind": name}`.
    [[nodiscard]] Handle<std::string> errorKind() const {
        return Handle<std::string>::raw(detail::single("errorKind", _name));
    }

    /// @brief The action refusal the last failure was, if it was one.
    /// @return `{"refusal": name}`: `null`, or `{code, args}`; `refusalText` words it.
    [[nodiscard]] Handle<Value> refusal() const { return Handle<Value>::raw(detail::single("refusal", _name)); }

    /// @brief Whether the signed-in principal may run the query.
    /// @return `{"can": name}`.
    [[nodiscard]] Handle<bool> can() const { return Handle<bool>::raw(detail::single("can", _name)); }

    /// @brief The query without its action type.
    /// @return The reference.
    operator QueryRef() const { return QueryRef{_name}; }

private:
    std::string _name;
};

/// @brief A mutation declared by a scope.
/// @tparam Action The action it runs; `::morph::model::ActionTraits<Action>::Result` is the result's type.
template <typename Action>
class MutationHandle {
public:
    /// @brief The result's C++ type.
    using Result = ::morph::model::ActionTraits<Action>::Result;

    /// @brief A mutation by name.
    /// @param name The mutation's name.
    explicit MutationHandle(std::string name) : _name{std::move(name)} {}

    /// @brief The mutation's name.
    /// @return The name.
    [[nodiscard]] std::string const& name() const noexcept { return _name; }

    /// @brief The last run's result.
    /// @return `{"result": name}`; `at` on it reads a field with `get`.
    [[nodiscard]] Handle<Result> result() const { return Handle<Result>::raw(detail::single("result", _name)); }

    /// @brief Whether a run is in flight.
    /// @return `{"pending": name}`.
    [[nodiscard]] Handle<bool> pending() const { return Handle<bool>::raw(detail::single("pending", _name)); }

    /// @brief The last run's error text.
    ///
    /// For an action refusal, its message. For any other failure, never the exception's text, which is logged:
    /// the catalogue's `morph.failure.generic` in the session's locale, or `This could not be completed.`.
    /// @return `{"error": name}`.
    [[nodiscard]] Handle<std::string> error() const {
        return Handle<std::string>::raw(detail::single("error", _name));
    }

    /// @brief The kind of the last run's error.
    /// @return `{"errorKind": name}`.
    [[nodiscard]] Handle<std::string> errorKind() const {
        return Handle<std::string>::raw(detail::single("errorKind", _name));
    }

    /// @brief The action refusal the last failure was, if it was one.
    /// @return `{"refusal": name}`: `null`, or `{code, args}`; `refusalText` words it.
    [[nodiscard]] Handle<Value> refusal() const { return Handle<Value>::raw(detail::single("refusal", _name)); }

    /// @brief Whether the signed-in principal may run the mutation.
    /// @return `{"can": name}`.
    [[nodiscard]] Handle<bool> can() const { return Handle<bool>::raw(detail::single("can", _name)); }

    /// @brief The mutation without its action type.
    /// @return The reference.
    operator MutationRef() const { return MutationRef{_name}; }

private:
    std::string _name;
};

/// @brief One field of an action body: a member of the action, and the expression that fills it.
/// @tparam Action The action.
template <typename Action>
class BodyField {
public:
    /// @brief A field: a member pointer of the action, so a renamed field or another action's field is a compile
    ///        error, and a value that can stand for the member's type.
    ///
    /// A `morph::Secret<T>` member takes what a `T` member takes. A plain `std::string` member cannot decode `null`,
    /// so a handle bound to one is written `coalesce(value, "")`: an input the user never touched sends `""` and
    /// reaches the action's validation instead of failing to decode. A `std::optional` or `forms::Blankable` member
    /// takes the handle as it is, keeping `null` for "never set".
    /// @tparam Member The member's type.
    /// @tparam V      The value's C++ type: a handle or a constant.
    /// @param member The member.
    /// @param value  The value.
    template <typename Member, typename V>
        requires detail::Operand<V> && (detail::assignable<typename detail::ValueOf<V>::type,
                                                           typename ::morph::detail::Revealed<Member>::Type>())
    BodyField(Member Action::* member, V const& value)
        : _name{detail::memberName(member)},
          _json(memberJson<typename ::morph::detail::Revealed<Member>::Type>(value)) {}

    /// @brief The field's JSON name.
    /// @return The name.
    [[nodiscard]] std::string const& name() const noexcept { return _name; }

    /// @brief The field's expression.
    /// @return The JSON.
    [[nodiscard]] Json const& json() const noexcept { return _json; }

private:
    /// @brief The expression a member is filled with: a handle bound to a `std::string` member reads `null` as `""`.
    /// @tparam Member The member's type.
    /// @tparam V      The value's C++ type.
    /// @param value The value.
    /// @return The JSON.
    template <typename Member, typename V>
    [[nodiscard]] static Json memberJson(V const& value) {
        if constexpr (std::same_as<Member, std::string> && detail::IsHandle<V>::value) {
            return detail::call("coalesce", {detail::operandJson(value), detail::operandJson(std::string{})});
        } else {
            return detail::operandJson(value);
        }
    }

    std::string _name;
    Json _json = Json::object_t{};
};

/// @brief An action body: the action's members with expressions in place of values (spec 5 §11). C++ cannot
///        synthesise the action's struct with its members retyped, so a body lists `{&Action::member, value}` pairs.
/// @tparam Action The action.
template <typename Action>
class Body {
public:
    /// @brief An empty body; the query or mutation sends an empty object.
    Body() = default;

    /// @brief A body.
    /// @param fields The fields, in order.
    Body(std::initializer_list<BodyField<Action>> fields) : _fields{fields} {}

    /// @brief Whether the body has no fields.
    /// @return True when it has none.
    [[nodiscard]] bool empty() const noexcept { return _fields.empty(); }

    /// @brief The body's expression.
    /// @return `{"obj": {...}}`.
    [[nodiscard]] Json json() const {
        Json record = Json::object_t{};
        for (BodyField<Action> const& field : _fields) {
            detail::put(record, field.name(), field.json());
        }
        return detail::single("obj", std::move(record));
    }

private:
    std::vector<BodyField<Action>> _fields;
};

/// @brief A model alias of a scope.
/// @tparam Model The model type.
template <typename Model>
class ModelHandle {
public:
    /// @brief An alias.
    /// @param alias The alias.
    explicit ModelHandle(std::string alias) : _alias{std::move(alias)} {}

    /// @brief The alias.
    /// @return The alias.
    [[nodiscard]] std::string const& alias() const noexcept { return _alias; }

private:
    std::string _alias;
};

/// @brief How a model alias binds when no key expression is given (spec 5 §5).
enum class Instance : std::uint8_t {
    Default,  ///< `shared` when the catalog marks the model stateless, `private` otherwise.
    Private,  ///< An instance of the scope's own.
    Shared,   ///< The model's singleton.
};

/// @brief The opener's binding of an alias, for a screen opened as a dialog (`{"from": alias}`).
struct Borrow {
    /// @brief The opener's alias.
    std::string alias;
};

/// @brief A model alias's `instance`: a binding mode, a key expression, or a borrowed binding.
class InstanceSpec {
public:
    /// @brief The default binding.
    InstanceSpec() = default;

    /// @brief A binding mode.
    /// @param mode The mode.
    InstanceSpec(Instance mode)  // NOLINT(google-explicit-constructor, hicpp-explicit-conversions)
        : _mode{mode} {}

    /// @brief A borrowed binding.
    /// @param borrow The opener's alias.
    InstanceSpec(Borrow borrow)  // NOLINT(google-explicit-constructor, hicpp-explicit-conversions)
        : _borrowed{std::move(borrow.alias)} {}

    /// @brief A key expression: the shared instance the key selects. The model must be keyed.
    /// @tparam T The key's value type.
    /// @param key The key.
    template <typename T>
    InstanceSpec(Handle<T> const& key)  // NOLINT(google-explicit-constructor, hicpp-explicit-conversions)
        : _key{key} {}

    /// @brief The `instance` JSON.
    /// @return The JSON, or nothing for the default.
    [[nodiscard]] std::optional<Json> json() const {
        if (_key.present()) {
            return _key.json();
        }
        if (!_borrowed.empty()) {
            return detail::single("from", _borrowed);
        }
        if (_mode == Instance::Default) {
            return std::nullopt;
        }
        if (_mode == Instance::Private) {
            return Json(std::string{"private"});
        }
        return Json(std::string{"shared"});
    }

private:
    Instance _mode = Instance::Default;
    AnyHandle _key;
    std::string _borrowed;
};

/// @brief Options of a model alias.
struct ModelOptions {
    /// @brief How the alias binds its instance.
    InstanceSpec instance;
};

/// @brief Options of a query (spec 5 §5).
struct QueryOptions {
    /// @brief The gate; absent is always on.
    AnyHandle when;
    /// @brief How long the body must be stable before a fetch.
    std::chrono::milliseconds debounce{0};
    /// @brief The polling interval; zero does not poll.
    std::chrono::milliseconds refreshEvery{0};
    /// @brief How long a cached value counts as fresh.
    std::chrono::milliseconds staleTime{0};
};

/// @brief What a mutation run does while another is in flight.
enum class Mode : std::uint8_t {
    Exclusive,  ///< The run is refused (the default).
    Serial,     ///< Runs queue, one queue per `serialKey`.
    Latest,     ///< Every run is sent; only the newest reply applies.
    Parallel,   ///< Every run is sent; replies apply as they arrive.
};

/// @brief An `optimistic` write: the row a mutation run predicts before its reply.
struct Optimistic {
    /// @brief The query whose cached list it writes.
    std::optional<QueryRef> query;
    /// @brief The member of the query's record value that holds the list; empty when the value is the list itself.
    std::string at;
    /// @brief The row key, read against the run's body bound as `body`.
    AnyHandle key;
    /// @brief The predicted row, read against the run's body bound as `body`.
    AnyHandle with;
};

class Command;

/// @brief A command list, run as one batch.
class Commands {
public:
    /// @brief No commands.
    Commands() = default;

    /// @brief One command.
    /// @param command The command.
    Commands(Command const& command);  // NOLINT(google-explicit-constructor, hicpp-explicit-conversions)

    /// @brief Commands in order.
    /// @param commands The commands.
    Commands(std::initializer_list<Command> commands);

    /// @brief Whether the list is empty.
    /// @return True when it is.
    [[nodiscard]] bool empty() const noexcept { return _items.empty(); }

    /// @brief The list's JSON.
    /// @return An array of commands.
    [[nodiscard]] Json json() const { return Json::array_t(_items.begin(), _items.end()); }

private:
    std::vector<Json> _items;
};

/// @brief One command of `ui/1` (spec 5 §8, spec 6).
class Command {
public:
    /// @brief A command over its JSON, for a form no builder spells.
    /// @param json The command.
    // Parentheses, not braces: a braced Json from one Json may take glaze's initializer-list constructor and wrap
    // it in an array.
    explicit Command(Json json) : _json(std::move(json)) {}

    /// @brief The command's JSON.
    /// @return The JSON.
    [[nodiscard]] Json const& json() const noexcept { return _json; }

private:
    Json _json = Json::object_t{};
};

inline Commands::Commands(Command const& command) : _items{command.json()} {}

inline Commands::Commands(std::initializer_list<Command> commands) {
    _items.reserve(commands.size());
    for (Command const& command : commands) {
        _items.push_back(command.json());
    }
}

/// @brief Options of a mutation (spec 5 §5).
/// @tparam Action The action it runs.
template <typename Action>
struct MutationOptions {
    /// @brief The body; empty sends the body each `run` gives.
    Body<Action> body;
    /// @brief What a run does while another is in flight.
    Mode concurrency = Mode::Exclusive;
    /// @brief The queue key of `serial` runs.
    AnyHandle serialKey;
    /// @brief The row a run predicts before its reply.
    std::optional<Optimistic> optimistic;
    /// @brief Commands run after a success.
    Commands onSuccess;
    /// @brief Commands run after a failure.
    Commands onError;
    /// @brief Whether a run that cannot reach the server is queued offline.
    bool offlineQueue = false;
};

/// @brief Which changes a watch reacts to.
enum class Source : std::uint8_t {
    Any,   ///< Every change.
    User,  ///< Only the user's own edits.
};

/// @brief A validation across elements (spec 5 §6).
struct CheckOptions {
    /// @brief The check's id.
    std::string name;
    /// @brief The condition; `false` fails the check.
    Handle<bool> assertion;
    /// @brief The message added to each target's errors.
    AnyHandle message;
    /// @brief The elements the message attaches to.
    std::vector<Element> targets;
    /// @brief Whether a failure blocks `ready`.
    bool blocking = false;
};

class Node;

/// @brief A list of view nodes.
class Nodes {
public:
    /// @brief No nodes.
    Nodes() = default;

    /// @brief One node.
    /// @param node The node.
    Nodes(Node const& node);  // NOLINT(google-explicit-constructor, hicpp-explicit-conversions)

    /// @brief Nodes in order.
    /// @param nodes The nodes.
    Nodes(std::initializer_list<Node> nodes);

    /// @brief Nodes in order.
    /// @param nodes The nodes.
    Nodes(std::vector<Node> const& nodes);  // NOLINT(google-explicit-constructor, hicpp-explicit-conversions)

    /// @brief Whether the list is empty.
    /// @return True when it is.
    [[nodiscard]] bool empty() const noexcept { return _items.empty(); }

    /// @brief The list's JSON.
    /// @return An array of nodes.
    [[nodiscard]] Json json() const { return Json::array_t(_items.begin(), _items.end()); }

    /// @brief The catalog facts of the models and actions the nodes name.
    /// @return The facts.
    [[nodiscard]] CatalogFacts const& facts() const noexcept { return _facts; }

private:
    void add(Node const& node);

    std::vector<Json> _items;
    CatalogFacts _facts;
};

/// @brief A view node (spec 5 §9). The kind's own properties come from its builder's options; the properties every
///        node takes come from the member functions, each of which returns a copy with the property set.
class Node {
public:
    /// @brief A node over its JSON, for a kind no builder spells.
    /// @param json  The node.
    /// @param facts The catalog facts of the models and actions it names.
    explicit Node(Json json, CatalogFacts facts = {}) : _json(std::move(json)), _facts{std::move(facts)} {}

    /// @brief The node's JSON.
    /// @return The JSON.
    [[nodiscard]] Json const& json() const noexcept { return _json; }

    /// @brief The catalog facts of the models and actions the node names.
    /// @return The facts.
    [[nodiscard]] CatalogFacts const& facts() const noexcept { return _facts; }

    /// @brief A property set to an expression; an absent expression leaves the node as it is.
    /// @param key   The property.
    /// @param value The expression.
    /// @return The node with it.
    [[nodiscard]] Node with(std::string const& key, AnyHandle const& value) const {
        Node out = *this;
        if (value.present()) {
            detail::put(out._json, key, value.json());
        }
        return out;
    }

    /// @brief A property set to a plain string.
    /// @param key   The property.
    /// @param value The string.
    /// @return The node with it.
    [[nodiscard]] Node withText(std::string const& key, std::string const& value) const {
        Node out = *this;
        detail::put(out._json, key, value);
        return out;
    }

    /// @brief The element id, by which relations read its values.
    /// @param element The element.
    /// @return The node with it.
    [[nodiscard]] Node id(Element const& element) const { return withText("id", element.name()); }

    /// @brief Whether the node shows.
    /// @param condition The condition.
    /// @return The node with it.
    [[nodiscard]] Node visible(AnyHandle const& condition) const { return with("visible", condition); }

    /// @brief Whether the node is enabled.
    /// @param condition The condition.
    /// @return The node with it.
    [[nodiscard]] Node enabled(AnyHandle const& condition) const { return with("enabled", condition); }

    /// @brief A tooltip.
    /// @param text The text.
    /// @return The node with it.
    [[nodiscard]] Node tooltip(AnyHandle const& text) const { return with("tooltip", text); }

    /// @brief The width's sizing: `"content"`, `{"fixed": n}`, `{"stretch": w}` or `{"percent": n}`, such as
    ///        `content()`, `fixed(n)`, `stretch()` or `percent(n)` give.
    /// @param sizing The sizing.
    /// @return The node with it.
    [[nodiscard]] Node sizing(AnyHandle const& sizing) const { return with("sizing", sizing); }

    /// @brief The sizing of both dimensions, as a `{width, height}` record; an absent one is content. Literal
    ///        sizings (`content()`, `fixed(n)`, `stretch(w)`) make a literal record, which the loader checks; another
    ///        is evaluated at mount.
    /// @param width  The width's sizing.
    /// @param height The height's sizing.
    /// @return The node with it.
    [[nodiscard]] Node sizing(AnyHandle const& width, AnyHandle const& height) const {
        std::optional<Json> const literalWidth = width.present() ? detail::literalOf(width.json()) : Json{};
        std::optional<Json> const literalHeight = height.present() ? detail::literalOf(height.json()) : Json{};
        Json record = Json::object_t{};
        if (literalWidth && literalHeight) {
            if (width.present()) {
                detail::put(record, "width", *literalWidth);
            }
            if (height.present()) {
                detail::put(record, "height", *literalHeight);
            }
            return with("sizing", AnyHandle::raw(detail::single("lit", std::move(record))));
        }
        if (width.present()) {
            detail::put(record, "width", width.json());
        }
        if (height.present()) {
            detail::put(record, "height", height.json());
        }
        return with("sizing", AnyHandle::raw(detail::single("obj", std::move(record))));
    }

    /// @brief Where the node sits in its row, column or grid, in place of the container's `align`.
    /// @param align The alignment.
    /// @return The node with it.
    [[nodiscard]] Node alignSelf(Align align) const { return withText("alignSelf", detail::alignName(align)); }

    /// @brief Lays the node's sides at its parent's edges, past the parent's horizontal padding, while its siblings
    ///        stay inside it. The parent is a column, a panel or a tab page, and the node its direct child; the loader
    ///        refuses it anywhere else.
    /// @return The node with it.
    [[nodiscard]] Node bleed() const {
        Node out = *this;
        detail::put(out._json, "bleed", true);
        return out;
    }

    /// @brief The least width, in backend units.
    /// @param units The bound, 0 or more.
    /// @return The node with it.
    [[nodiscard]] Node minWidth(int units) const { return with("minWidth", AnyHandle{std::int64_t{units}}); }

    /// @brief The most width, in backend units.
    /// @param units The bound, 0 or more.
    /// @return The node with it.
    [[nodiscard]] Node maxWidth(int units) const { return with("maxWidth", AnyHandle{std::int64_t{units}}); }

    /// @brief The least height, in backend units.
    /// @param units The bound, 0 or more.
    /// @return The node with it.
    [[nodiscard]] Node minHeight(int units) const { return with("minHeight", AnyHandle{std::int64_t{units}}); }

    /// @brief The most height, in backend units.
    /// @param units The bound, 0 or more.
    /// @return The node with it.
    [[nodiscard]] Node maxHeight(int units) const { return with("maxHeight", AnyHandle{std::int64_t{units}}); }

    /// @brief The grid columns the node spans.
    /// @param columns The span.
    /// @return The node with it.
    [[nodiscard]] Node span(AnyHandle const& columns) const { return with("span", columns); }

    /// @brief Whether the node takes focus when it mounts.
    /// @param focus The condition.
    /// @return The node with it.
    [[nodiscard]] Node autofocus(AnyHandle const& focus) const { return with("autofocus", focus); }

    /// @brief A stable identifier for automated tests.
    /// @param name The identifier.
    /// @return The node with it.
    [[nodiscard]] Node testId(std::string const& name) const { return withText("testId", name); }

    /// @brief A named token set for the subtree.
    /// @param name The token set.
    /// @return The node with it.
    [[nodiscard]] Node surface(std::string const& name) const { return withText("surface", name); }

    /// @brief A named token set for the subtree, as a literal: the overload a string literal picks.
    /// @param name The token set.
    /// @return The node with it.
    [[nodiscard]] Node surface(char const* name) const { return withText("surface", name); }

    /// @brief A token set for the subtree that follows the data: the surface's name, or `""` for the theme's
    ///        default.
    /// @param name An expression of the surface's name.
    /// @return The node with it.
    [[nodiscard]] Node surface(AnyHandle const& name) const { return with("surface", name); }

    /// @brief The accessible name and role.
    /// @param name The name.
    /// @param role The role; empty for the kind's own.
    /// @return The node with it.
    [[nodiscard]] Node a11y(AnyHandle const& name, std::string const& role = {}) const {
        Node out = *this;
        Json part = Json::object_t{};
        if (name.present()) {
            detail::put(part, "name", name.json());
        }
        if (!role.empty()) {
            detail::put(part, "role", role);
        }
        detail::put(out._json, "a11y", std::move(part));
        return out;
    }

    /// @brief Makes the node draggable.
    /// @param payload The payload a drop receives.
    /// @return The node with it.
    [[nodiscard]] Node drag(AnyHandle const& payload) const {
        Node out = *this;
        detail::put(out._json, "drag", detail::single("payload", payload.json()));
        return out;
    }

    /// @brief Makes the node a drop target.
    /// @param accepts The payloads it accepts.
    /// @param onDrop  The commands run with the payload as `event`.
    /// @return The node with it.
    [[nodiscard]] Node drop(AnyHandle const& accepts, Commands const& onDrop) const {
        Node out = *this;
        Json part = Json::object_t{};
        if (accepts.present()) {
            detail::put(part, "accepts", accepts.json());
        }
        detail::put(part, "onDrop", onDrop.json());
        detail::put(out._json, "drop", std::move(part));
        return out;
    }

    /// @brief Makes the node a drop target that tells where on it a drop landed.
    /// @param accepts   The payloads it accepts.
    /// @param positions The positions it takes, from `"before"`, `"after"` and `"into"`; written as a constant list.
    /// @param onDrop    The commands run with `{key, position}` as `event`.
    /// @return The node with it.
    [[nodiscard]] Node drop(AnyHandle const& accepts, std::initializer_list<std::string_view> positions,
                            Commands const& onDrop) const {
        Node out = *this;
        Json part = Json::object_t{};
        if (accepts.present()) {
            detail::put(part, "accepts", accepts.json());
        }
        Json names = Json::array_t{};
        for (std::string_view const name : positions) {
            std::get<Json::array_t>(names.data).emplace_back(std::string{name});
        }
        Json literal = Json::object_t{};
        detail::put(literal, "lit", std::move(names));
        detail::put(part, "positions", std::move(literal));
        detail::put(part, "onDrop", onDrop.json());
        detail::put(out._json, "drop", std::move(part));
        return out;
    }

    /// @brief A key binding.
    /// @param chord    The chord, such as `Ctrl+S`.
    /// @param commands The commands.
    /// @return The node with it.
    [[nodiscard]] Node key(std::string const& chord, Commands const& commands) const {
        Node out = *this;
        auto const entry = std::get<Json::object_t>(out._json.data).try_emplace(std::string{"keys"}, Json::object_t{});
        detail::put(entry.first->second, chord, commands.json());
        return out;
    }

    /// @brief Whether an input or text is read-only.
    /// @param condition The condition.
    /// @return The node with it.
    [[nodiscard]] Node readonly(AnyHandle const& condition) const { return with("readonly", condition); }

    /// @brief Whether an input or text is required.
    /// @param condition The condition.
    /// @return The node with it.
    [[nodiscard]] Node required(AnyHandle const& condition) const { return with("required", condition); }

    /// @brief Errors shown on an input or text.
    /// @param errors The errors.
    /// @return The node with them.
    [[nodiscard]] Node errors(AnyHandle const& errors) const { return with("errors", errors); }

    /// @brief Whether an input or text shows a value that is being recalculated.
    /// @param condition The condition.
    /// @return The node with it.
    [[nodiscard]] Node stale(AnyHandle const& condition) const { return with("stale", condition); }

    /// @brief A line that describes an input, drawn under it and announced as its accessible description; a text
    ///        refuses it.
    /// @param text The line.
    /// @return The node with it.
    [[nodiscard]] Node description(AnyHandle const& text) const { return with("description", text); }

    /// @brief A hint drawn after an input's caption and its required mark, such as the range a value must lie in; a
    ///        text refuses it, and an input that shows no caption draws none.
    /// @param text The hint.
    /// @return The node with it.
    [[nodiscard]] Node labelHint(AnyHandle const& text) const { return with("labelHint", text); }

    /// @brief An evaluation of an input's value that does not make it invalid (`ok`, `warn`, `err`, `info`; `null`
    ///        for none): it outlines the input and colours its description. A text refuses it.
    /// @param tone The tone's name.
    /// @return The node with it.
    [[nodiscard]] Node tone(AnyHandle const& tone) const { return with("tone", tone); }

private:
    Json _json = Json::object_t{};
    CatalogFacts _facts;
};

inline Nodes::Nodes(Node const& node) { add(node); }

inline Nodes::Nodes(std::initializer_list<Node> nodes) {
    _items.reserve(nodes.size());
    for (Node const& node : nodes) {
        add(node);
    }
}

inline Nodes::Nodes(std::vector<Node> const& nodes) {
    _items.reserve(nodes.size());
    for (Node const& node : nodes) {
        add(node);
    }
}

inline void Nodes::add(Node const& node) {
    _items.push_back(node.json());
    _facts.merge(node.facts());
}

namespace detail {

/// @brief A document type name for a C++ type, as `params` and `state` declare it.
/// @tparam T The C++ type.
/// @return `bool`, `int`, `string`, `decimal`, `quantity`, `timestamp`, `list<T>`, `T?` for an optional or a
///         `forms::Blankable`, for an enum the type its JSON has (`string` for one written by name, `int`
///         otherwise), or `record` for any other class. Any other type does not compile.
template <typename T>
[[nodiscard]] std::string typeName() {
    if constexpr (IsOptional<T>::value) {
        return typeName<typename T::value_type>() + "?";
    } else if constexpr (IsVector<T>::value) {
        return "list<" + typeName<typename T::value_type>() + ">";
    } else if constexpr (IsBlankable<T>::value) {
        return typeName<typename IsBlankable<T>::Held>() + "?";
    } else if constexpr (std::is_enum_v<T>) {
        return ::morph::json::write(T{}).value_or(std::string{}).starts_with('"') ? "string" : "int";
    } else if constexpr (std::same_as<T, bool>) {
        return "bool";
    } else if constexpr (std::integral<T>) {
        return "int";
    } else if constexpr (std::same_as<T, std::string>) {
        return "string";
    } else if constexpr (std::floating_point<T> || std::same_as<T, math::Rational> || std::same_as<T, Decimal>) {
        return "decimal";
    } else if constexpr (std::same_as<T, Quantity>) {
        return "quantity";
    } else if constexpr (std::same_as<T, time::DateTime>) {
        return "timestamp";
    } else {
        static_assert(std::is_class_v<T>, "a state, a parameter or a value point holds a value a document can write");
        return "record";
    }
}

}  // namespace detail

/// @brief A scope's declarations (spec 5 §3): model aliases, state, `let`, queries, mutations, watches and checks.
///        A row, a dialog, a drawer and a `switch` case declare theirs on the scope their builder hands over.
class DeclScope {
public:
    /// @brief An empty scope.
    DeclScope() = default;

    /// @brief A model alias.
    /// @tparam Model The model type; `::morph::model::ModelTraits<Model>` names it.
    /// @param alias   The alias.
    /// @param options How it binds.
    /// @return The alias's handle.
    template <typename Model>
    ModelHandle<Model> model(std::string const& alias, ModelOptions const& options = {}) {
        Json decl = Json::object_t{};
        detail::put(decl, "type", std::string{::morph::model::ModelTraits<Model>::typeId()});
        if (auto instance = options.instance.json()) {
            detail::put(decl, "instance", std::move(*instance));
        }
        detail::put(_models, alias, std::move(decl));
        _facts.model<Model>();
        return ModelHandle<Model>{alias};
    }

    /// @brief State with a declared type and no initial value; it starts `null`.
    /// @tparam T The state's type.
    /// @param name The state's name.
    /// @return The read of the state.
    template <typename T>
    Handle<T> state(std::string const& name) {
        return declareState<T>(name, {});
    }

    /// @brief State initialised from an expression; its type is `T`'s.
    /// @tparam T The state's type.
    /// @param name The state's name.
    /// @param init The initial value.
    /// @return The read of the state.
    template <typename T>
    Handle<T> state(std::string const& name, Handle<T> const& init) {
        return declareState<T>(name, init);
    }

    /// @brief State initialised from a constant; its type is the constant's.
    /// @tparam L The constant's C++ type.
    /// @param name The state's name.
    /// @param init The initial value.
    /// @return The read of the state.
    template <typename L>
        requires detail::Literal<L>
    Handle<detail::LiteralT<L>> state(std::string const& name, L const& init) {
        return declareState<detail::LiteralT<L>>(name, Handle<detail::LiteralT<L>>{init});
    }

    /// @brief A derived value (`let`).
    /// @tparam T The value type.
    /// @param name  The name.
    /// @param value The expression.
    /// @return The read of the name.
    template <typename T>
    Handle<T> let(std::string const& name, Handle<T> const& value) {
        detail::put(_lets, name, value.json());
        return author::ref<T>(name);
    }

    /// @brief A query (spec 5 §5).
    /// @tparam Action The action it runs.
    /// @tparam Model  The model type of the alias; it must run the action.
    /// @param name    The query's name.
    /// @param model   The alias it goes through.
    /// @param body    The body, which is the query's key.
    /// @param options The gate and timing.
    /// @return The query's handle.
    template <typename Action, typename Model>
        requires Runs<Model, Action>
    QueryHandle<Action> query(std::string const& name, ModelHandle<Model> const& model, Body<Action> const& body = {},
                              QueryOptions const& options = {}) {
        declareQuery<Model, Action>(name, model.alias(), "action", body, options);
        return QueryHandle<Action>{name};
    }

    /// @brief A query that evaluates an action without running it: the server returns its calculated fields and
    ///        field errors (spec 5 §7).
    /// @tparam Action The action it evaluates.
    /// @tparam Model  The model type of the alias; it must run the action.
    /// @param name    The query's name.
    /// @param model   The alias it goes through.
    /// @param body    The body, which is the query's key.
    /// @param options The gate and timing.
    /// @return The query's handle. Its value is the action body as the server reconciled it, computed fields
    ///         filled, with `errors` and `ready` beside the fields.
    template <typename Action, typename Model>
        requires Executes<Model, Action>
    QueryHandle<Action, Action> evaluate(std::string const& name, ModelHandle<Model> const& model,
                                         Body<Action> const& body = {}, QueryOptions const& options = {}) {
        declareQuery<Model, Action>(name, model.alias(), "evaluate", body, options);
        return QueryHandle<Action, Action>{name};
    }

    /// @brief A mutation (spec 5 §5).
    /// @tparam Action The action it runs.
    /// @tparam Model  The model type of the alias; it must run the action.
    /// @param name    The mutation's name.
    /// @param model   The alias it goes through.
    /// @param options Its body, concurrency, optimistic write and command lists.
    /// @return The mutation's handle.
    template <typename Action, typename Model>
        requires Executes<Model, Action>
    MutationHandle<Action> mutation(std::string const& name, ModelHandle<Model> const& model,
                                    MutationOptions<Action> const& options = {}) {
        Json decl = Json::object_t{};
        detail::put(decl, "model", model.alias());
        detail::put(decl, "action", std::string{::morph::model::ActionTraits<Action>::typeId()});
        if (!options.body.empty()) {
            detail::put(decl, "body", options.body.json());
        }
        writeMutation(decl, options.concurrency, options.serialKey, options.optimistic, options.onSuccess,
                      options.onError, options.offlineQueue);
        detail::put(_mutations, name, std::move(decl));
        _facts.action<Model, Action>();
        return MutationHandle<Action>{name};
    }

    /// @brief A cascade: commands that run when a value changes (spec 5 §6).
    /// @param watched  The value watched.
    /// @param commands The commands.
    /// @param source   Which changes run it.
    void watch(AnyHandle const& watched, Commands const& commands, Source source = Source::Any) {
        Json decl = Json::object_t{};
        detail::put(decl, "on", watched.json());
        if (source == Source::User) {
            detail::put(decl, "source", std::string{"user"});
        }
        detail::put(decl, "do", commands.json());
        _watches.push_back(std::move(decl));
    }

    /// @brief A validation across elements (spec 5 §6).
    /// @param options The check.
    void check(CheckOptions const& options) {
        Json decl = Json::object_t{};
        detail::put(decl, "id", options.name);
        detail::put(decl, "assert", options.assertion.json());
        if (options.message.present()) {
            detail::put(decl, "message", options.message.json());
        }
        if (!options.targets.empty()) {
            Json::array_t targets;
            targets.reserve(options.targets.size());
            for (Element const& target : options.targets) {
                targets.emplace_back(target.name());
            }
            detail::put(decl, "targets", std::move(targets));
        }
        if (options.blocking) {
            detail::put(decl, "blocking", true);
        }
        _checks.push_back(std::move(decl));
    }

    /// @brief Whether the scope declares nothing.
    /// @return True when it declares nothing.
    [[nodiscard]] bool empty() const {
        std::size_t const declared = detail::members(_models) + detail::members(_state) + detail::members(_lets) +
                                     detail::members(_queries) + detail::members(_mutations) + _watches.size() +
                                     _checks.size();
        return declared == 0;
    }

    /// @brief Writes the declarations into a document or a `"scope"` object, in the document's order.
    /// @param out The object to write into.
    void writeTo(Json& out) const {
        detail::putSection(out, "models", _models);
        detail::putSection(out, "state", _state);
        detail::putSection(out, "let", _lets);
        detail::putSection(out, "queries", _queries);
        detail::putSection(out, "mutations", _mutations);
        if (!_watches.empty()) {
            detail::put(out, "watch", _watches);
        }
        if (!_checks.empty()) {
            detail::put(out, "checks", _checks);
        }
    }

    /// @brief The catalog facts of the models and actions the scope names.
    /// @return The facts.
    [[nodiscard]] CatalogFacts const& facts() const noexcept { return _facts; }

protected:
    /// @brief The catalog facts, for a scope that records more.
    /// @return The facts.
    [[nodiscard]] CatalogFacts& recordedFacts() noexcept { return _facts; }

private:
    template <typename T>
    Handle<T> declareState(std::string const& name, Handle<T> const& init) {
        Json decl = Json::object_t{};
        if constexpr (!std::same_as<T, Any>) {
            detail::put(decl, "type", detail::typeName<T>());
        }
        if (init.present()) {
            detail::put(decl, "init", init.json());
        }
        detail::put(_state, name, std::move(decl));
        return author::ref<T>(name);
    }

    template <typename Model, typename Action>
    void declareQuery(std::string const& name, std::string const& alias, char const* actionKey,
                      Body<Action> const& body, QueryOptions const& options) {
        Json decl = Json::object_t{};
        detail::put(decl, "model", alias);
        detail::put(decl, actionKey, std::string{::morph::model::ActionTraits<Action>::typeId()});
        if (!body.empty()) {
            detail::put(decl, "body", body.json());
        }
        if (options.when.present()) {
            detail::put(decl, "when", options.when.json());
        }
        auto duration = [&decl](char const* key, std::chrono::milliseconds value) {
            if (value.count() != 0) {
                detail::put(decl, key, value.count());
            }
        };
        duration("debounce", options.debounce);
        duration("refreshEvery", options.refreshEvery);
        duration("staleTime", options.staleTime);
        detail::put(_queries, name, std::move(decl));
        _facts.action<Model, Action>();
    }
    static void writeMutation(Json& decl, Mode concurrency, AnyHandle const& serialKey,
                              std::optional<Optimistic> const& optimistic, Commands const& onSuccess,
                              Commands const& onError, bool offlineQueue) {
        static constexpr std::array<char const*, 4> kModes = {"exclusive", "serial", "latest", "parallel"};
        if (concurrency != Mode::Exclusive) {
            detail::put(decl, "concurrency", std::string{kModes.at(static_cast<std::size_t>(concurrency))});
        }
        if (serialKey.present()) {
            detail::put(decl, "serialKey", serialKey.json());
        }
        if (optimistic) {
            if (!optimistic->query) {
                throw AuthoringError{"an `optimistic` write names the query whose row it writes"};
            }
            Json part = Json::object_t{};
            detail::put(part, "query", optimistic->query->name());
            if (!optimistic->at.empty()) {
                detail::put(part, "at", optimistic->at);
            }
            detail::put(part, "key", optimistic->key.json());
            detail::put(part, "with", optimistic->with.json());
            detail::put(decl, "optimistic", std::move(part));
        }
        if (!onSuccess.empty()) {
            detail::put(decl, "onSuccess", onSuccess.json());
        }
        if (!onError.empty()) {
            detail::put(decl, "onError", onError.json());
        }
        if (offlineQueue) {
            detail::put(decl, "offline", std::string{"queue"});
        }
    }

    Json _models = Json::object_t{};
    Json _state = Json::object_t{};
    Json _lets = Json::object_t{};
    Json _queries = Json::object_t{};
    Json _mutations = Json::object_t{};
    Json::array_t _watches;
    Json::array_t _checks;
    CatalogFacts _facts;
};

/// @brief The scope a row of a `table` or `forEach` declares its own state, queries and model aliases on.
using RowScope = DeclScope;

/// @brief When a scope's element errors show (spec 5 §6).
enum class ShowErrors : std::uint8_t {
    Touched,  ///< Once the element has been touched.
    Submit,   ///< Once the form or dialog has been submitted.
    Always,   ///< At once.
};

/// @brief The spelling of a `ShowErrors`.
/// @param when The policy.
/// @return `touched`, `submit` or `always`.
[[nodiscard]] inline std::string showErrorsName(ShowErrors when) {
    static constexpr std::array<char const*, 3> kNames = {"touched", "submit", "always"};
    return kNames.at(static_cast<std::size_t>(when));
}

/// @brief A prop type of a component: how a value crosses into QML (spec 5 §10).
enum class PropType : std::uint8_t {
    String,  ///< Text.
    Bool,    ///< A boolean.
    Int,     ///< An integer, as text.
    Exact,   ///< An exact decimal or quantity, as text.
    Number,  ///< A double, for charts.
    Json,    ///< Structured data as JSON text, an exact value inside it as `{num, den, dp}`.
    Data,    ///< Structured data as JSON text, an exact value inside it as a plain JSON number, for drawing.
    File,    ///< A file reference, fetched as an `image` fetches its own: the component gets its state and its URL.
};

/// @brief A custom or host component (spec 5 §10).
struct ComponentOptions {
    /// @brief The content hash of a delivered component, `sha256:<64 hex digits>`; empty for a host component.
    std::string qml;
    /// @brief The name of a host component the client carries; empty for a delivered one.
    std::string host;
    /// @brief The host component's version.
    std::int64_t version = 0;
    /// @brief The props and their types.
    std::vector<std::pair<std::string, PropType>> props;
    /// @brief The events and their payload types.
    std::vector<std::pair<std::string, std::string>> events;
    /// @brief The built-in subtree a renderer shows when it cannot load the component; it reads the props through
    ///        `prop(name)`.
    std::optional<Node> fallback;
};

/// @brief A declared component, for `custom` nodes.
class ComponentRef {
public:
    /// @brief A component by name.
    /// @param name The component's name.
    explicit ComponentRef(std::string name) : _name{std::move(name)} {}

    /// @brief The component's name.
    /// @return The name.
    [[nodiscard]] std::string const& name() const noexcept { return _name; }

private:
    std::string _name;
};

/// @brief A declared part, for `place` nodes.
class PartRef {
public:
    /// @brief A part by name.
    /// @param name The part's name.
    explicit PartRef(std::string name) : _name{std::move(name)} {}

    /// @brief The part's name.
    /// @return The name.
    [[nodiscard]] std::string const& name() const noexcept { return _name; }

private:
    std::string _name;
};

/// @brief A customization point (spec 5 §12b).
class Point {
public:
    /// @brief A point by name.
    /// @param name The point's name.
    explicit Point(std::string name) : _name{std::move(name)} {}

    /// @brief The point's name.
    /// @return The name.
    [[nodiscard]] std::string const& name() const noexcept { return _name; }

    /// @brief The user's choice at the point.
    /// @param path A path inside the choice; empty for the whole.
    /// @return `{"pref": "point.path"}`.
    [[nodiscard]] AnyHandle pref(std::string const& path = {}) const {
        return AnyHandle::raw(detail::single("pref", path.empty() ? _name : _name + "." + path));
    }

private:
    std::string _name;
};

/// @brief An item of a `menu`; `items` nests a submenu.
struct MenuItem {
    /// @brief The entry's id, a name: what choosing an entry of a screen head's own menu (`Scope::menu`) names. A
    ///        `menu` node's entries take none.
    std::string id;
    /// @brief The label.
    AnyHandle label;
    /// @brief An icon.
    AnyHandle icon;
    /// @brief The shortcut shown beside it.
    std::string keys;
    /// @brief Whether a checkable item is checked.
    AnyHandle checked;
    /// @brief Whether it is enabled.
    AnyHandle enabled;
    /// @brief Commands run when it is chosen.
    Commands onClick;
    /// @brief A submenu.
    std::vector<MenuItem> items;
    /// @brief Whether the item is a line between entries; a separator writes no other key.
    bool separator = false;
    /// @brief A muted line of help with the entry.
    AnyHandle description;
    /// @brief Whether the entry is shown, a condition; absent shows it.
    AnyHandle visible;
    /// @brief Whether the item is the heading of the entries after it, its `label`; a heading writes no other key but
    ///        `visible`.
    bool heading = false;
};

/// @brief The heading of the menu entries after it, up to the next heading or separator.
/// @param label   The text.
/// @param visible When it is shown, a condition; absent shows it.
/// @return The item.
[[nodiscard]] inline MenuItem menuHeading(AnyHandle label, AnyHandle visible = {}) {
    return MenuItem{.label = std::move(label), .visible = std::move(visible), .heading = true};
}

/// @brief A line between menu entries.
/// @return The item.
[[nodiscard]] inline MenuItem menuSeparator() { return MenuItem{.separator = true}; }

namespace detail {

/// @brief A menu item's JSON.
/// @param item The item.
/// @return The JSON.
// NOLINTNEXTLINE(misc-no-recursion): a submenu is written item by item; the nesting is the document's own.
[[nodiscard]] inline Json menuItem(MenuItem const& item) {
    Json json = Json::object_t{};
    if (item.separator) {
        detail::put(json, "separator", true);
        return json;
    }
    auto put = [&json](char const* key, AnyHandle const& value) {
        if (value.present()) {
            detail::put(json, key, value.json());
        }
    };
    if (item.heading) {
        detail::put(json, "heading", true);
        put("label", item.label);
        put("visible", item.visible);
        return json;
    }
    if (!item.id.empty()) {
        detail::put(json, "id", item.id);
    }
    put("label", item.label);
    put("icon", item.icon);
    if (!item.keys.empty()) {
        detail::put(json, "keys", item.keys);
    }
    put("checked", item.checked);
    put("enabled", item.enabled);
    put("description", item.description);
    put("visible", item.visible);
    if (!item.onClick.empty()) {
        detail::put(json, "onClick", item.onClick.json());
    }
    if (!item.items.empty()) {
        Json::array_t items;
        items.reserve(item.items.size());
        for (MenuItem const& child : item.items) {
            items.push_back(menuItem(child));
        }
        detail::put(json, "items", std::move(items));
    }
    return json;
}

}  // namespace detail

/// @brief A status badge of the screen's head (`screen.status`).
struct HeadBadgeOptions {
    /// @brief The badge's text.
    AnyHandle text;
    /// @brief Its tone: `neutral`, `info`, `ok`, `warn` or `err`.
    AnyHandle tone;
    /// @brief The name of an icon.
    AnyHandle icon;
    /// @brief Whether it is shown; absent shows it.
    AnyHandle visible;
};

/// @brief A button of a screen's head (`screen.action`), or of a dialog's or drawer's footer.
struct ActionButtonOptions {
    /// @brief The action's id, unique in its list: a name.
    std::string id;
    /// @brief The label; required.
    AnyHandle label;
    /// @brief The name of an icon.
    AnyHandle icon;
    /// @brief A condition: while true the button draws its icon alone and its label is its accessible name and
    ///        tooltip. Needs an `icon`; absent draws the label.
    AnyHandle iconOnly;
    /// @brief How much it stands out; `Normal` writes no key.
    ButtonEmphasis emphasis = ButtonEmphasis::Normal;
    /// @brief Whether it can be run; absent enables it.
    AnyHandle enabled;
    /// @brief Whether it is shown; absent shows it.
    AnyHandle visible;
    /// @brief Commands run when it is clicked, in the scope its list belongs to.
    Commands onClick;
};

/// @brief A search field of a screen's head (`screen.tool`): a controlled line of text.
struct HeadSearchOptions {
    /// @brief The tool's id, unique among the head's tools: a name.
    std::string id;
    /// @brief The accessible name; required. The head draws no caption.
    AnyHandle label;
    /// @brief The text it shows; the user's edits come back through `onChange`.
    AnyHandle value;
    /// @brief Shown while it is empty.
    AnyHandle placeholder;
    /// @brief Commands run after each user edit, with `event` the text.
    Commands onChange;
    /// @brief Commands run when the user submits it, with `event` its text.
    Commands onSubmit;
    /// @brief The width in units; 0 writes no key, which is 30.
    int width = 0;
    /// @brief Whether it is shown; absent shows it.
    AnyHandle visible;
    /// @brief Whether it can be used; absent enables it.
    AnyHandle enabled;
};

/// @brief A select of a screen's head (`screen.tool`): a controlled choice of one option.
struct HeadSelectOptions {
    /// @brief The tool's id, unique among the head's tools: a name.
    std::string id;
    /// @brief The accessible name; required. The head draws no caption.
    AnyHandle label;
    /// @brief The options, as a `select`'s; required.
    AnyHandle options;
    /// @brief The chosen key; the user's choice comes back through `onChoose`.
    AnyHandle selected;
    /// @brief Commands run when the user chooses, with `event` the chosen key.
    Commands onChoose;
    /// @brief The width in units; 0 writes no key, which is the content's.
    int width = 0;
    /// @brief Whether it is shown; absent shows it.
    AnyHandle visible;
    /// @brief Whether it can be used; absent enables it.
    AnyHandle enabled;
};

namespace detail {

/// @brief An expression key of a part, left out when absent.
/// @param json  The part.
/// @param key   The key.
/// @param value The expression.
inline void putPresent(Json& json, char const* key, AnyHandle const& value) {
    if (value.present()) {
        detail::put(json, key, value.json());
    }
}

/// @brief A `headBadge` part's JSON.
/// @param badge The badge.
/// @return The JSON.
[[nodiscard]] inline Json headBadge(HeadBadgeOptions const& badge) {
    Json json = Json::object_t{};
    putPresent(json, "tone", badge.tone);
    putPresent(json, "text", badge.text);
    putPresent(json, "icon", badge.icon);
    putPresent(json, "visible", badge.visible);
    return json;
}

/// @brief A `headTool` part's JSON, the keys both kinds share.
/// @param toolId  The id.
/// @param kind    `search` or `select`.
/// @param label   The accessible name.
/// @param width   The width in units; 0 writes none.
/// @param visible Whether it is shown.
/// @param enabled Whether it can be used.
/// @return The JSON.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the part's keys, in the order the document lists them.
[[nodiscard]] inline Json headTool(std::string const& toolId, char const* kind, AnyHandle const& label, int width,
                                   AnyHandle const& visible, AnyHandle const& enabled) {
    Json json = Json::object_t{};
    detail::put(json, "id", toolId);
    detail::put(json, "kind", std::string{kind});
    putPresent(json, "label", label);
    if (width > 0) {
        detail::put(json, "width", static_cast<std::int64_t>(width));
    }
    putPresent(json, "visible", visible);
    putPresent(json, "enabled", enabled);
    return json;
}

/// @brief An `actionButton` part's JSON.
/// @param action The button.
/// @return The JSON.
[[nodiscard]] inline Json actionButton(ActionButtonOptions const& action) {
    Json json = Json::object_t{};
    detail::put(json, "id", action.id);
    putPresent(json, "label", action.label);
    putPresent(json, "icon", action.icon);
    putPresent(json, "iconOnly", action.iconOnly);
    if (action.emphasis != ButtonEmphasis::Normal) {
        detail::put(json, "emphasis", std::string{emphasisName(action.emphasis)});
    }
    putPresent(json, "enabled", action.enabled);
    putPresent(json, "visible", action.visible);
    if (!action.onClick.empty()) {
        detail::put(json, "onClick", action.onClick.json());
    }
    return json;
}

/// @brief Appends @p item to the array at @p key of @p json, making the array on first use.
/// @param json The object.
/// @param key  The key.
/// @param item The item.
inline void append(Json& json, char const* key, Json item) {
    auto& object = std::get<Json::object_t>(json.data);
    Json::object_t::iterator found = object.find(key);
    if (found == object.end()) {
        detail::put(json, key, Json::array_t{});
        found = object.find(key);
    }
    std::get<Json::array_t>(found->second.data).push_back(std::move(item));
}

}  // namespace detail

/// @brief The screen's own scope: its declarations, params, lifecycle keys, components and customization points.
class Scope : public DeclScope {
public:
    /// @brief A typed param, set by navigation.
    /// @tparam T The param's type.
    /// @param name The param's name.
    /// @return The read of the param.
    template <typename T>
    Handle<T> param(std::string const& name) {
        detail::put(_params, name, detail::typeName<T>());
        return author::ref<T>(name);
    }

    /// @brief The screen's title.
    /// @param title The expression.
    void title(AnyHandle const& title) { detail::put(_head, "title", title.json()); }

    /// @brief The screen's identity: two screens with equal identities are one.
    /// @param identity The expression.
    void identity(AnyHandle const& identity) { detail::put(_head, "identity", identity.json()); }

    /// @brief Whether the screen has unsaved changes.
    /// @param dirty The condition.
    void dirty(AnyHandle const& dirty) { detail::put(_head, "dirty", dirty.json()); }

    /// @brief The title as runs (`spans`), which a shell that knows them draws in its top bar in place of `title`: an
    ///        identifier in the monospace face beside plain words. `title` stays the tab's caption.
    /// @param runs The runs.
    void titleSpans(AnyHandle const& runs) { detail::put(_head, "titleSpans", runs.json()); }

    /// @brief The head's line above the title.
    /// @param eyebrow The expression.
    void eyebrow(AnyHandle const& eyebrow) { detail::put(_head, "eyebrow", eyebrow.json()); }

    /// @brief The head's line above the title as runs (`spans`), which a shell that knows them draws in place of the
    ///        `eyebrow` beside it.
    /// @param runs The runs.
    void eyebrowSpans(AnyHandle const& runs) { detail::put(_head, "eyebrowSpans", runs.json()); }

    /// @brief The head's line under the title.
    /// @param subtitle The expression.
    void subtitle(AnyHandle const& subtitle) { detail::put(_head, "subtitle", subtitle.json()); }

    /// @brief The head's line under the title as runs (`spans`), which a shell that knows them draws in place of the
    ///        `subtitle` beside it: an identifier in the monospace face, a bold word.
    /// @param runs The runs.
    void subtitleSpans(AnyHandle const& runs) { detail::put(_head, "subtitleSpans", runs.json()); }

    /// @brief Where the head's lead (the subtitle and the badges) sits: an expression of `"below"` (the default, under
    ///        the title), `"inline"` (on the title's line, after it) or `"end"` (at the trailing edge of the head's
    ///        first line, after the tools and before the actions). A literal is checked at load.
    /// @param placement The expression.
    void leadPlacement(AnyHandle const& placement) { detail::put(_head, "leadPlacement", placement.json()); }

    /// @brief The text role of the head's title: an expression of `"heading"` (the default) or `"headline"`, a
    ///        record's identity set a step larger. A literal is checked at load.
    /// @param role The expression.
    void titleRole(AnyHandle const& role) { detail::put(_head, "titleRole", role.json()); }

    /// @brief The surface the shell draws its top bar on while the screen is shown: an expression of a surface's
    ///        name, `null` for none.
    /// @param surface The expression.
    void headSurface(AnyHandle const& surface) { detail::put(_head, "headSurface", surface.json()); }

    /// @brief The surface the shell draws the page area on while the screen is shown: an expression of a surface's
    ///        name, `null` for the built-in `page` surface.
    /// @param surface The expression.
    void pageSurface(AnyHandle const& surface) { detail::put(_head, "pageSurface", surface.json()); }

    /// @brief Appends a status badge to the head.
    /// @param badge The badge.
    void status(HeadBadgeOptions const& badge) { detail::append(_head, "status", detail::headBadge(badge)); }

    /// @brief Appends an action to the head, run in the screen scope.
    /// @param action The action; its id is unique among the head's actions.
    void action(ActionButtonOptions const& action) { detail::append(_head, "actions", detail::actionButton(action)); }

    /// @brief Appends a search field to the head's tools, run in the screen scope.
    /// @param search The field; its id is unique among the head's tools.
    void tool(HeadSearchOptions const& search) {
        Json json = detail::headTool(search.id, "search", search.label, search.width, search.visible, search.enabled);
        detail::putPresent(json, "value", search.value);
        detail::putPresent(json, "placeholder", search.placeholder);
        if (!search.onChange.empty()) {
            detail::put(json, "onChange", search.onChange.json());
        }
        if (!search.onSubmit.empty()) {
            detail::put(json, "onSubmit", search.onSubmit.json());
        }
        detail::append(_head, "tools", std::move(json));
    }

    /// @brief Appends a select to the head's tools, run in the screen scope.
    /// @param select The select; its id is unique among the head's tools.
    void tool(HeadSelectOptions const& select) {
        Json json = detail::headTool(select.id, "select", select.label, select.width, select.visible, select.enabled);
        detail::putPresent(json, "options", select.options);
        detail::putPresent(json, "selected", select.selected);
        if (!select.onChoose.empty()) {
            detail::put(json, "onChoose", select.onChoose.json());
        }
        detail::append(_head, "tools", std::move(json));
    }

    /// @brief Appends an entry to the head's own menu, drawn behind one icon button after the actions and run in the
    ///        screen scope.
    /// @param item The entry: one that is chosen has an id, unique across the head's menu; a separator or a submenu
    ///        has none.
    void menu(MenuItem const& item) { detail::append(_head, "menu", detail::menuItem(item)); }

    /// @brief The accessible name of the head menu's trigger; absent is "More actions".
    /// @param label The expression.
    void menuLabel(AnyHandle const& label) { detail::put(_head, "menuLabel", label.json()); }

    /// @brief Commands run when the screen mounts.
    /// @param commands The commands.
    void onMount(Commands const& commands) { detail::put(_lifecycle, "onMount", commands.json()); }

    /// @brief Commands run when the screen unmounts.
    /// @param commands The commands.
    void onUnmount(Commands const& commands) { detail::put(_lifecycle, "onUnmount", commands.json()); }

    /// @brief Commands run when the screen is asked to close; `cancelClose()` keeps it open.
    /// @param commands The commands.
    void onClose(Commands const& commands) { detail::put(_lifecycle, "onClose", commands.json()); }

    /// @brief Commands run when the host asks the screen to save.
    /// @param commands The commands.
    void onSave(Commands const& commands) { detail::put(_lifecycle, "onSave", commands.json()); }

    /// @brief Commands run after a backend switch.
    /// @param commands The commands.
    void onBackendChange(Commands const& commands) { detail::put(_lifecycle, "onBackendChange", commands.json()); }

    /// @brief A screen-wide key binding.
    /// @param chord    The chord.
    /// @param commands The commands.
    void key(std::string const& chord, Commands const& commands) { detail::put(_keys, chord, commands.json()); }

    /// @brief When the screen's element errors show.
    /// @param when The policy.
    void showErrors(ShowErrors when) { _showErrors = showErrorsName(when); }

    /// @brief A query started before the screen mounts; its body reads only params.
    /// @param query The query.
    void prefetch(QueryRef const& query) { _prefetch.emplace_back(query.name()); }

    /// @brief A custom or host component.
    /// @param name    The component's name.
    /// @param options The component.
    /// @return The reference `custom` nodes name.
    ComponentRef component(std::string const& name, ComponentOptions const& options) {
        static constexpr std::array<char const*, 8> kPropTypes = {"string", "bool", "int",  "exact",
                                                                  "number", "json", "data", "file"};
        Json decl = Json::object_t{};
        if (!options.qml.empty()) {
            detail::put(decl, "qml", options.qml);
        }
        if (!options.host.empty()) {
            detail::put(decl, "host", options.host);
            detail::put(decl, "version", options.version);
        }
        Json props = Json::object_t{};
        for (auto const& [prop, type] : options.props) {
            detail::put(props, prop, std::string{kPropTypes.at(static_cast<std::size_t>(type))});
        }
        detail::put(decl, "props", std::move(props));
        if (!options.events.empty()) {
            Json events = Json::object_t{};
            for (auto const& [event, type] : options.events) {
                detail::put(events, event, type);
            }
            detail::put(decl, "events", std::move(events));
        }
        if (options.fallback) {
            detail::put(decl, "fallback", options.fallback->json());
            recordedFacts().merge(options.fallback->facts());
        }
        detail::put(_components, name, std::move(decl));
        return ComponentRef{name};
    }

    /// @brief A part: a piece of the view that is written once and shown wherever `place` names it.
    /// @param name   The part's name.
    /// @param params What a place gives it, by name, each with its document type (`string`, `bool?`); read in the body
    ///               through `arg`.
    /// @param body   Declares on the part's own scope, which each place has for itself, and returns the view.
    /// @return The reference `place` nodes name.
    PartRef part(std::string const& name, std::vector<std::pair<std::string, std::string>> const& params,
                 std::function<Node(DeclScope&)> const& body) {
        DeclScope scope;
        Node const view = body(scope);
        Json decl = Json::object_t{};
        if (!params.empty()) {
            Json types = Json::object_t{};
            for (auto const& [param, type] : params) {
                detail::put(types, param, type);
            }
            detail::put(decl, "params", std::move(types));
        }
        if (!scope.empty()) {
            Json declared = Json::object_t{};
            scope.writeTo(declared);
            detail::put(decl, "scope", std::move(declared));
        }
        detail::put(decl, "view", view.json());
        recordedFacts().merge(scope.facts());
        recordedFacts().merge(view.facts());
        detail::put(_parts, name, std::move(decl));
        return PartRef{name};
    }

    /// @brief A part that moves: it is built once, and the first of its places whose condition holds shows it, with
    ///        what is typed in it, the focus and the scroll positions. It takes no params.
    /// @param name The part's name.
    /// @param body Declares on the part's own scope and returns the view.
    /// @return The reference `placeWhen` nodes name.
    PartRef movingPart(std::string const& name, std::function<Node(DeclScope&)> const& body) {
        PartRef made = part(name, {}, body);
        Json& decl = std::get<Json::object_t>(_parts.data).find(name)->second;
        detail::put(decl, "moves", true);
        return made;
    }

    /// @brief A `columns` point: the user reorders, hides and resizes a table's columns.
    /// @param name  The point's name.
    /// @param table The table.
    /// @return The point.
    Point columnsPoint(std::string const& name, Element const& table) {
        Json decl = Json::object_t{};
        detail::put(decl, "kind", std::string{"columns"});
        detail::put(decl, "of", table.name());
        return addPoint(name, std::move(decl));
    }

    /// @brief An `arrange` point: the user reorders and hides the children of a column or row, each of which has an
    ///        id.
    /// @param name      The point's name.
    /// @param container The column or row.
    /// @return The point.
    Point arrangePoint(std::string const& name, Element const& container) {
        Json decl = Json::object_t{};
        detail::put(decl, "kind", std::string{"arrange"});
        detail::put(decl, "of", container.name());
        return addPoint(name, std::move(decl));
    }

    /// @brief A `choice` point: one of a list of options.
    /// @param name     The point's name.
    /// @param options  The options.
    /// @param fallback The default; empty for none.
    /// @return The point.
    Point choicePoint(std::string const& name, std::vector<std::string> const& options,
                      std::string const& fallback = {}) {
        Json decl = Json::object_t{};
        detail::put(decl, "kind", std::string{"choice"});
        detail::put(decl, "options", Json::array_t(options.begin(), options.end()));
        if (!fallback.empty()) {
            detail::put(decl, "default", fallback);
        }
        return addPoint(name, std::move(decl));
    }

    /// @brief A `value` point: one typed setting.
    /// @tparam T The setting's type.
    /// @param name     The point's name.
    /// @param fallback The default; null writes none.
    /// @return The point.
    template <typename T>
    Point valuePoint(std::string const& name, Value const& fallback = {}) {
        Json decl = Json::object_t{};
        detail::put(decl, "kind", std::string{"value"});
        detail::put(decl, "type", detail::typeName<T>());
        if (!fallback.isNull()) {
            detail::put(decl, "default", valueToJson(fallback));
        }
        return addPoint(name, std::move(decl));
    }

    /// @brief A `layout` or `saved` point.
    /// @param name The point's name.
    /// @param kind `layout` or `saved`.
    /// @return The point.
    Point point(std::string const& name, std::string const& kind) {
        Json decl = Json::object_t{};
        detail::put(decl, "kind", kind);
        return addPoint(name, std::move(decl));
    }

    /// @brief The document's JSON with a view.
    /// @param documentId The document id.
    /// @param view       The view.
    /// @return The document.
    [[nodiscard]] Json document(std::string const& documentId, Node const& view) const {
        Json out = Json::object_t{};
        detail::put(out, "vocab", std::string{kVocabulary});
        detail::put(out, "id", documentId);
        for (auto const& [key, value] : std::get<Json::object_t>(_head.data)) {
            detail::put(out, key, value);
        }
        detail::putSection(out, "params", _params);
        writeTo(out);
        for (auto const& [key, value] : std::get<Json::object_t>(_lifecycle.data)) {
            detail::put(out, key, value);
        }
        detail::putSection(out, "keys", _keys);
        if (!_showErrors.empty()) {
            detail::put(out, "showErrors", _showErrors);
        }
        if (!_prefetch.empty()) {
            detail::put(out, "prefetch", _prefetch);
        }
        detail::putSection(out, "components", _components);
        detail::putSection(out, "parts", _parts);
        detail::putSection(out, "customize", _customize);
        detail::put(out, "view", view.json());
        return out;
    }

private:
    Point addPoint(std::string const& name, Json decl) {
        detail::put(_customize, name, std::move(decl));
        return Point{name};
    }

    Json _head = Json::object_t{};
    Json _params = Json::object_t{};
    Json _lifecycle = Json::object_t{};
    Json _keys = Json::object_t{};
    std::string _showErrors;
    Json::array_t _prefetch;
    Json _components = Json::object_t{};
    Json _parts = Json::object_t{};
    Json _customize = Json::object_t{};
};

// ── Commands ─────────────────────────────────────────────────────────────────────────────────────────────────────

namespace detail {

/// @brief A command with one key.
/// @param key   The command's key.
/// @param value The key's value.
/// @return The command.
[[nodiscard]] inline Command command(std::string_view key, Json value) {
    return Command{single(key, std::move(value))};
}

}  // namespace detail

/// @brief `set`: writes a state, an input's value or an app name.
/// @param target The state or element, as its read.
/// @param value  The value.
/// @return The command.
/// @throws AuthoringError when @p target is not a named read.
[[nodiscard]] inline Command set(AnyHandle const& target, AnyHandle const& value) {
    Json json = Json::object_t{};
    detail::put(json, "set", detail::refPath(target.json(), "`set`"));
    detail::put(json, "value", value.json());
    return Command{std::move(json)};
}

/// @brief `reset`: a state to its init, or a dialog's scope.
/// @param target The state, as its read.
/// @return The command.
/// @throws AuthoringError when @p target is not a named read.
[[nodiscard]] inline Command reset(AnyHandle const& target) {
    return detail::command("reset", detail::refPath(target.json(), "`reset`"));
}

/// @brief Options of `run`.
struct RunOptions {
    /// @brief A list to run the mutation once per element of, as one batch.
    AnyHandle each;
    /// @brief With `each`, the element's name inside the body; without it, the name the reply is bound to for the
    ///        later steps of the enclosing `seq`.
    std::string as;
};

/// @brief `run`: runs a mutation.
/// @tparam Action The mutation's action.
/// @param mutation The mutation.
/// @param body     The body; empty for the mutation's own.
/// @param options  `each` and `as`.
/// @return The command.
template <typename Action>
[[nodiscard]] Command run(MutationHandle<Action> const& mutation, Body<Action> const& body = {},
                          RunOptions const& options = {}) {
    Json json = Json::object_t{};
    detail::put(json, "run", mutation.name());
    if (!body.empty()) {
        detail::put(json, "body", body.json());
    }
    if (options.each.present()) {
        detail::put(json, "each", options.each.json());
    }
    if (!options.as.empty()) {
        detail::put(json, "as", options.as);
    }
    return Command{std::move(json)};
}

/// @brief `refetch`: refetches a query.
/// @param query The query.
/// @return The command.
[[nodiscard]] inline Command refetch(QueryRef const& query) { return detail::command("refetch", query.name()); }

/// @brief `open`: opens a dialog or drawer.
/// @param dialog The dialog.
/// @return The command.
[[nodiscard]] inline Command open(Element const& dialog) { return detail::command("open", dialog.name()); }

/// @brief `close`: closes a dialog or drawer.
/// @param dialog The dialog.
/// @return The command.
[[nodiscard]] inline Command close(Element const& dialog) { return detail::command("close", dialog.name()); }

/// @brief `close` of the innermost dialog or drawer whose content holds the command list. Outside every dialog and
///        drawer it ends the screen, through the host. Inside a component it names only a dialog or drawer of the
///        component's own, and with none it is reported and fails.
/// @param current `self`.
/// @return The command.
[[nodiscard]] inline Command close(Self current) {
    static_cast<void>(current);
    return detail::command("close", std::string{"self"});
}

/// @brief `focus`: moves the keyboard focus to an element.
/// @param target The element.
/// @return The command.
[[nodiscard]] inline Command focus(Element const& target) { return detail::command("focus", target.name()); }

/// @brief `focus`: moves the keyboard focus to an element of one row.
/// @param target The element, declared in the rows of a `table`, `forEach` or `tree`.
/// @param row    The row's key.
/// @return The command.
[[nodiscard]] inline Command focus(Element const& target, AnyHandle const& row) {
    Json json = Json::object_t{};
    detail::put(json, "focus", target.name());
    detail::put(json, "row", row.json());
    return Command{std::move(json)};
}

/// @brief How `navigate` opens a screen.
enum class OpenAs : std::uint8_t {
    Default,  ///< The host's choice.
    Tab,      ///< A tab.
    Dialog,   ///< A dialog, which returns through `onResult` or `onCancel`.
    Drawer,   ///< A drawer.
    Window,   ///< A window.
};

/// @brief Options of `navigate`.
struct NavigateOptions {
    /// @brief The screen's params, a record.
    AnyHandle params;
    /// @brief How the screen opens.
    OpenAs as = OpenAs::Default;
    /// @brief Commands run with the value a dialog returns, as `event`.
    Commands onResult;
    /// @brief Commands run when a dialog is cancelled.
    Commands onCancel;
};

namespace detail {

/// @brief Writes `navigate`'s options.
/// @param json    The command.
/// @param options The options.
/// @return The command.
[[nodiscard]] inline Command navigation(Json json, NavigateOptions const& options) {
    static constexpr std::array<char const*, 5> kModes = {"", "tab", "dialog", "drawer", "window"};
    if (options.params.present()) {
        detail::put(json, "params", options.params.json());
    }
    if (options.as != OpenAs::Default) {
        detail::put(json, "as", std::string{kModes.at(static_cast<std::size_t>(options.as))});
    }
    if (!options.onResult.empty()) {
        detail::put(json, "onResult", options.onResult.json());
    }
    if (!options.onCancel.empty()) {
        detail::put(json, "onCancel", options.onCancel.json());
    }
    return Command{std::move(json)};
}

}  // namespace detail

/// @brief `navigate` to a screen by id.
/// @param screenId The screen.
/// @param options  Params, how it opens, and what runs when it returns.
/// @return The command.
[[nodiscard]] inline Command navigate(std::string const& screenId, NavigateOptions const& options = {}) {
    return detail::navigation(detail::single("navigate", screenId), options);
}

/// @brief `navigate` to a route.
/// @param route   The route expression.
/// @param options Params, how it opens, and what runs when it returns.
/// @return The command.
[[nodiscard]] inline Command navigateRoute(AnyHandle const& route, NavigateOptions const& options = {}) {
    return detail::navigation(detail::single("navigate", detail::single("route", route.json())), options);
}

/// @brief `return`: a dialog screen's result.
/// @param value The value.
/// @return The command.
[[nodiscard]] inline Command returnWith(AnyHandle const& value) { return detail::command("return", value.json()); }

/// @brief `host`: a command the application registered with the client.
/// @param name The command.
/// @param args Its arguments; absent for none.
/// @return The command.
[[nodiscard]] inline Command host(std::string const& name, AnyHandle const& args = {}) {
    Json json = Json::object_t{};
    detail::put(json, "host", name);
    if (args.present()) {
        detail::put(json, "args", args.json());
    }
    return Command{std::move(json)};
}

/// @brief `switchBackend`: switches to a named backend.
/// @param name The backend.
/// @return The command.
[[nodiscard]] inline Command switchBackend(std::string const& name) { return detail::command("switchBackend", name); }

/// @brief `resetPrefs`: resets a customization point to the document's default.
/// @param point The point.
/// @return The command.
[[nodiscard]] inline Command resetPrefs(Point const& point) { return detail::command("resetPrefs", point.name()); }

/// @brief `resetPrefs` of every point of the screen.
/// @return The command.
[[nodiscard]] inline Command resetAllPrefs() { return detail::command("resetPrefs", std::string{"all"}); }

/// @brief `setLocale`: switches the client's locale.
/// @param locale The locale, such as `de`.
/// @return The command.
[[nodiscard]] inline Command setLocale(std::string const& locale) { return detail::command("setLocale", locale); }

/// @brief `setContext`: asks the shell to change the scope its switcher holds.
/// @param value The option's value, an expression.
/// @return The command.
[[nodiscard]] inline Command setContext(AnyHandle const& value) { return detail::command("setContext", value.json()); }

/// @brief The role of a notification.
enum class Role : std::uint8_t {
    Info,     ///< Information.
    Success,  ///< A success.
    Warning,  ///< A warning.
    Error,    ///< An error.
};

/// @brief `notify`: shows a notification.
/// @param message The message.
/// @param role    Its role.
/// @return The command.
[[nodiscard]] inline Command notify(AnyHandle const& message, Role role = Role::Info) {
    static constexpr std::array<char const*, 4> kRoles = {"info", "success", "warning", "error"};
    Json json = Json::object_t{};
    detail::put(json, "notify", message.json());
    if (role != Role::Info) {
        detail::put(json, "role", std::string{kRoles.at(static_cast<std::size_t>(role))});
    }
    return Command{std::move(json)};
}

/// @brief `seq`: steps in order; a failed step stops the rest.
/// @param steps The steps.
/// @return The command.
[[nodiscard]] inline Command seq(Commands const& steps) { return detail::command("seq", steps.json()); }

/// @brief `all`: steps started together.
/// @param steps The steps.
/// @return The command.
[[nodiscard]] inline Command all(Commands const& steps) { return detail::command("all", steps.json()); }

/// @brief `if`: commands chosen by a condition.
/// @param condition The condition.
/// @param then      The commands when it is true.
/// @param otherwise The commands otherwise; empty runs nothing.
/// @return The command.
[[nodiscard]] inline Command ifThen(AnyHandle const& condition, Commands const& then, Commands const& otherwise = {}) {
    Json::array_t parts{condition.json(), then.json()};
    if (!otherwise.empty()) {
        parts.push_back(otherwise.json());
    }
    return detail::command("if", std::move(parts));
}

/// @brief `cancelClose`: keeps a screen open, inside `onClose`.
/// @return The command.
[[nodiscard]] inline Command cancelClose() { return detail::command("cancelClose", true); }

/// @brief `retry`: refetches every failed query of a boundary, inside its `error`.
/// @return The command.
[[nodiscard]] inline Command retry() { return detail::command("retry", true); }

/// @brief `signIn`: runs a sign-in mutation and installs the token it returns.
/// @param mutation The mutation.
/// @return The command.
[[nodiscard]] inline Command signIn(MutationRef const& mutation) {
    return detail::command("signIn", detail::single("from", mutation.name()));
}

/// @brief `signOut`.
/// @return The command.
[[nodiscard]] inline Command signOut() { return detail::command("signOut", true); }

/// @brief Options of `upload`.
struct UploadOptions {
    /// @brief The name the reply is bound to for later steps.
    std::string as;
    /// @brief The transfer id, whose `progress`, `pending` and `error` are element values.
    std::string transfer;
};

/// @brief `upload`: sends a file through a mutation (`files/1`).
/// @param file     The file reference.
/// @param mutation The mutation.
/// @param options  `as` and the transfer id.
/// @return The command.
[[nodiscard]] inline Command upload(AnyHandle const& file, MutationRef const& mutation,
                                    UploadOptions const& options = {}) {
    Json json = Json::object_t{};
    detail::put(json, "upload", file.json());
    detail::put(json, "to", mutation.name());
    if (!options.as.empty()) {
        detail::put(json, "as", options.as);
    }
    if (!options.transfer.empty()) {
        detail::put(json, "id", options.transfer);
    }
    return Command{std::move(json)};
}

/// @brief `download` to a file the user picks.
/// @param file The file reference.
/// @param name The suggested name; absent for none.
/// @return The command.
[[nodiscard]] inline Command downloadToFile(AnyHandle const& file, AnyHandle const& name = {}) {
    Json json = Json::object_t{};
    detail::put(json, "download", file.json());
    detail::put(json, "save", std::string{"dialog"});
    if (name.present()) {
        detail::put(json, "name", name.json());
    }
    return Command{std::move(json)};
}

/// @brief `download` to a preview URL, bound to a state.
/// @param file  The file reference.
/// @param state The state the URL is written to, as its read.
/// @return The command.
/// @throws AuthoringError when @p state is not a named read.
[[nodiscard]] inline Command downloadToPreview(AnyHandle const& file, AnyHandle const& state) {
    Json json = Json::object_t{};
    detail::put(json, "download", file.json());
    detail::put(json, "to", std::string{"preview"});
    detail::put(json, "as", detail::refPath(state.json(), "a download to preview"));
    return Command{std::move(json)};
}

// ── View nodes ───────────────────────────────────────────────────────────────────────────────────────────────────

namespace detail {

/// @brief Builds a node's JSON key by key, leaving out what is absent.
class NodeWriter {
public:
    /// @brief A node of a kind.
    /// @param kind The kind.
    explicit NodeWriter(std::string_view kind) { detail::put(_json, "kind", std::string{kind}); }

    /// @brief An expression property.
    /// @param key   The key.
    /// @param value The expression.
    /// @return This writer.
    NodeWriter& put(char const* key, AnyHandle const& value) {
        if (value.present()) {
            detail::put(_json, key, value.json());
        }
        return *this;
    }

    /// @brief A command list.
    /// @param key      The key.
    /// @param commands The commands.
    /// @return This writer.
    NodeWriter& put(char const* key, Commands const& commands) {
        if (!commands.empty()) {
            detail::put(_json, key, commands.json());
        }
        return *this;
    }

    /// @brief A node list.
    /// @param key   The key.
    /// @param nodes The nodes.
    /// @return This writer.
    NodeWriter& put(char const* key, Nodes const& nodes) {
        if (!nodes.empty()) {
            detail::put(_json, key, nodes.json());
            _facts.merge(nodes.facts());
        }
        return *this;
    }

    /// @brief A plain string.
    /// @param key   The key.
    /// @param value The string; empty leaves it out.
    /// @return This writer.
    NodeWriter& text(char const* key, std::string const& value) {
        if (!value.empty()) {
            detail::put(_json, key, value);
        }
        return *this;
    }

    /// @brief A literal `true` flag.
    /// @param key The key.
    /// @return This writer.
    NodeWriter& flag(char const* key) {
        detail::put(_json, key, true);
        return *this;
    }

    /// @brief Any JSON.
    /// @param key   The key.
    /// @param value The JSON.
    /// @return This writer.
    NodeWriter& raw(char const* key, Json value) {
        detail::put(_json, key, std::move(value));
        return *this;
    }

    /// @brief The declarations of the scope the node creates.
    /// @param scope The scope; one that declares nothing is left out.
    /// @return This writer.
    NodeWriter& scope(DeclScope const& scope) {
        _facts.merge(scope.facts());
        if (!scope.empty()) {
            Json decls = Json::object_t{};
            scope.writeTo(decls);
            detail::put(_json, "scope", std::move(decls));
        }
        return *this;
    }

    /// @brief Adds catalog facts.
    /// @param facts The facts.
    /// @return This writer.
    NodeWriter& facts(CatalogFacts const& facts) {
        _facts.merge(facts);
        return *this;
    }

    /// @brief The node.
    /// @return The node.
    [[nodiscard]] Node done() const { return Node{_json, _facts}; }

private:
    Json _json = Json::object_t{};
    CatalogFacts _facts;
};

}  // namespace detail

/// @brief The look of a run of text: its weight, its face and its colour.
struct SpanStyle {
    /// @brief Whether the run is drawn in the strong weight.
    bool strong = false;
    /// @brief Whether the run is drawn in the theme's monospace face.
    bool mono = false;
    /// @brief The tone (`ok`, `warn`, `err`, `info`) whose colour the run is drawn in; absent keeps the text's own.
    AnyHandle tone;
};

/// @brief A run of text in a span list with the look @p style gives: `{"obj": {"text": …, "strong": true, …}}`, each
///        flag and the tone written only when set.
/// @param text  The run's text; data is never parsed for markup.
/// @param style Its weight, face and colour.
/// @return The run.
[[nodiscard]] inline AnyHandle styled(AnyHandle const& text, SpanStyle const& style) {
    std::vector<std::pair<std::string, AnyHandle>> fields{{"text", text}};
    if (style.strong) {
        fields.emplace_back("strong", AnyHandle{true});
    }
    if (style.mono) {
        fields.emplace_back("mono", AnyHandle{true});
    }
    if (style.tone.present()) {
        fields.emplace_back("tone", style.tone);
    }
    return obj(fields);
}

/// @brief The run of a banner's spans that is its action, drawn as a link at its place in the sentence. The banner's
///        `actionStyle` is `Link`; the loader refuses the run anywhere else and a second one in the same spans.
/// @param text The link's text.
/// @return The run.
[[nodiscard]] inline AnyHandle actionRun(AnyHandle const& text) {
    return obj(std::vector<std::pair<std::string, AnyHandle>>{{"text", text}, {"action", AnyHandle{true}}});
}

/// @brief A run of text in the strong weight, for a span list.
/// @param text The run's text.
/// @return The run.
[[nodiscard]] inline AnyHandle strong(AnyHandle const& text) { return styled(text, {.strong = true}); }

/// @brief A run of text in the theme's monospace face, such as an identifier inside a sentence, for a span list.
/// @param text The run's text.
/// @return The run.
[[nodiscard]] inline AnyHandle mono(AnyHandle const& text) { return styled(text, {.mono = true}); }

/// @brief A run of text drawn in a tone's colour, for a span list.
/// @param text The run's text.
/// @param tone The tone: `ok`, `warn`, `err` or `info`; a computed one is read when the run is drawn.
/// @return The run.
[[nodiscard]] inline AnyHandle toned(AnyHandle const& text, AnyHandle const& tone) {
    return styled(text, {.tone = tone});
}

/// @brief A span list: the runs of a text, a banner, a key-value item, a dialog's or drawer's description or a
///        screen's subtitle, in order. A string is a plain run; `strong`, `mono`, `toned` and `styled` make the
///        others.
/// @param runs The runs.
/// @return The list, `{"list": [...]}`.
[[nodiscard]] inline AnyHandle spans(std::vector<AnyHandle> const& runs) { return list(runs); }

/// @brief Options of `text`.
struct TextOptions {
    /// @brief The text; beside `spans`, what a client that does not know spans draws.
    AnyHandle text;
    /// @brief The text as runs (`spans`), shown in place of `text` by a client that knows them.
    AnyHandle spans;
    /// @brief The typographic role, such as `heading`.
    AnyHandle role;
    /// @brief The tone (`ok`, `warn`, `err`, `info`; `neutral` or null for none) whose colour the text is drawn in,
    ///        whatever its role: the role keeps the size, weight and face.
    AnyHandle tone;
    /// @brief Whether the shown value is being recalculated.
    AnyHandle stale;
    /// @brief Where each line sits within the text's width; unset keeps the start. It shows nothing on a text that
    ///        is as wide as its content, so it belongs on a text that stretches or fills a table column.
    std::optional<TextAlign> align;
};

/// @brief A `text` node.
/// @param options The text.
/// @return The node.
[[nodiscard]] inline Node text(TextOptions const& options) {
    detail::NodeWriter node{"text"};
    node.put("text", options.text)
        .put("spans", options.spans)
        .put("role", options.role)
        .put("tone", options.tone)
        .put("stale", options.stale);
    if (options.align) {
        node.text("align", detail::textAlignName(*options.align));
    }
    return node.done();
}

/// @brief Options of `button`.
struct ButtonOptions {
    /// @brief The label: the button's text and its accessible name.
    AnyHandle label;
    /// @brief An icon of the theme's icon map; it never names the button.
    AnyHandle icon;
    /// @brief How much it stands out; `Normal` writes no key.
    ButtonEmphasis emphasis = ButtonEmphasis::Normal;
    /// @brief Commands run on a click.
    Commands onClick;
    /// @brief Commands run on activation by keyboard.
    Commands onActivate;
    /// @brief A push button or a list entry; absent writes no key, a push button.
    std::optional<ButtonStyle> style;
    /// @brief A condition: whether a list entry is the current one, or a push button is pressed in.
    AnyHandle selected;
    /// @brief A list entry's content, drawn in place of its label, which still names it; display kinds only, and only
    ///        with `ButtonStyle::Item`, which the loader checks.
    Nodes children;
    /// @brief The button's outline; `Default` writes no key.
    ControlShape shape = ControlShape::Default;
    /// @brief The button's density; `Normal` writes no key.
    ButtonSize size = ButtonSize::Normal;
    /// @brief Whether the caption is drawn in the `mono` text role's face.
    bool mono = false;
    /// @brief The caption's weight by its DTCG name, such as `semi-bold`; empty writes no key, the theme's weight.
    std::string_view weight;
};

/// @brief A `button` node.
/// @param options The button.
/// @return The node.
[[nodiscard]] inline Node button(ButtonOptions const& options) {
    detail::NodeWriter writer{"button"};
    if (options.emphasis != ButtonEmphasis::Normal) {
        writer.put("emphasis", std::string{emphasisName(options.emphasis)});
    }
    if (options.style) {
        writer.text("style", *options.style == ButtonStyle::Item ? "item" : "push");
    }
    if (options.shape != ControlShape::Default) {
        writer.text("shape", std::string{shapeName(options.shape)});
    }
    if (options.size != ButtonSize::Normal) {
        writer.text("size", std::string{sizeName(options.size)});
    }
    if (options.mono) {
        writer.flag("mono");
    }
    if (!options.weight.empty()) {
        writer.text("weight", std::string{options.weight});
    }
    return std::move(writer)
        .put("label", options.label)
        .put("icon", options.icon)
        .put("selected", options.selected)
        .put("onClick", options.onClick)
        .put("onActivate", options.onActivate)
        .put("children", options.children)
        .done();
}

/// @brief When a text input commits its draft.
enum class Commit : std::uint8_t {
    Change,  ///< On every edit.
    Blur,    ///< On loss of focus.
    Enter,   ///< On Enter.
};

/// @brief Options of `textInput`.
struct TextInputOptions {
    /// @brief The value.
    AnyHandle value;
    /// @brief The label: the accessible name.
    AnyHandle label;
    /// @brief Placeholder text.
    AnyHandle placeholder;
    /// @brief The input mode, such as `multiline` or `password`.
    AnyHandle mode;
    /// @brief An icon of the theme's icon map, drawn at the input's leading edge; empty shows none. Refused on a
    ///        multiline input.
    AnyHandle icon;
    /// @brief The unit the input shows, muted, at its trailing edge, and announces after its description, such as
    ///        `°C`; refused on a multiline input.
    AnyHandle unit;
    /// @brief The fraction digits a number is entered with, 0 or more; it may follow an expression, such as the
    ///        decimals of the currency a price is in. A text with more fraction digits is invalid. Refused on a
    ///        multiline input.
    AnyHandle decimals;
    /// @brief How much it stands out: `Prominent` for the screen's focal field, such as a scanner's; `Normal` writes
    ///        no key. Refused on a multiline input.
    InputEmphasis emphasis = InputEmphasis::Normal;
    /// @brief Text drawn muted at the input's leading edge inside it, and announced before the value, such as `±`;
    ///        refused on a multiline input.
    AnyHandle prefix;
    /// @brief Whether the text and the placeholder are drawn in the `mono` text role's face.
    bool mono = false;
    /// @brief Whether a multiline input wraps a line longer than the field. `false` writes `wrap: false`, and the
    ///        field scrolls sideways instead; `true` writes no key. Refused on an input that is not multiline.
    bool wrap = true;
    /// @brief Where the text sits: `Start`, `Center` or `End`; absent writes no key, the start. Refused on a
    ///        multiline input; `Stretch` is refused by the loader.
    std::optional<Align> align;
    /// @brief When the draft commits.
    std::optional<Commit> commitOn;
    /// @brief Commands run on every edit.
    Commands onChange;
    /// @brief Commands run on a commit.
    Commands onCommit;
    /// @brief Commands run on Enter in a single-line input.
    Commands onSubmit;
};

/// @brief A `textInput` node.
/// @param options The input.
/// @return The node.
[[nodiscard]] inline Node textInput(TextInputOptions const& options) {
    static constexpr std::array<char const*, 3> kCommits = {"change", "blur", "enter"};
    detail::NodeWriter node{"textInput"};
    node.put("value", options.value)
        .put("label", options.label)
        .put("placeholder", options.placeholder)
        .put("mode", options.mode)
        .put("icon", options.icon)
        .put("unit", options.unit)
        .put("decimals", options.decimals)
        .put("prefix", options.prefix);
    if (options.emphasis == InputEmphasis::Prominent) {
        node.text("emphasis", "prominent");
    }
    if (options.mono) {
        node.flag("mono");
    }
    if (!options.wrap) {
        node.raw("wrap", Json(false));
    }
    if (options.align) {
        node.text("align", detail::alignName(*options.align));
    }
    if (options.commitOn) {
        node.text("commitOn", kCommits.at(static_cast<std::size_t>(*options.commitOn)));
    }
    return node.put("onChange", options.onChange)
        .put("onCommit", options.onCommit)
        .put("onSubmit", options.onSubmit)
        .done();
}

/// @brief Options of `checkbox`.
struct CheckboxOptions {
    /// @brief The label.
    AnyHandle label;
    /// @brief Whether it is checked.
    AnyHandle checked;
    /// @brief Commands run on a toggle.
    Commands onToggle;
    /// @brief Commands run on a change.
    Commands onChange;
};

/// @brief A `checkbox` node.
/// @param options The checkbox.
/// @return The node.
[[nodiscard]] inline Node checkbox(CheckboxOptions const& options) {
    return detail::NodeWriter{"checkbox"}
        .put("label", options.label)
        .put("checked", options.checked)
        .put("onToggle", options.onToggle)
        .put("onChange", options.onChange)
        .done();
}

/// @brief What a select does with a selection its new options no longer hold.
enum class OnStale : std::uint8_t {
    Clear,  ///< Clears it.
    Keep,   ///< Keeps it.
};

/// @brief Options of `select`.
struct SelectOptions {
    /// @brief The options: a list of `{key, label}` records, each maybe with the heading it is gathered under,
    /// `group`,
    ///        and muted text at the end of its row, `detail`.
    AnyHandle options;
    /// @brief The selected key; with `multiple` the list of chosen keys, in the order chosen.
    AnyHandle selected;
    /// @brief The label: the accessible name.
    AnyHandle label;
    /// @brief The presentation, such as `radio`.
    AnyHandle style;
    /// @brief What happens to a selection the options no longer hold.
    std::optional<OnStale> onStale;
    /// @brief Commands run with the chosen key.
    Commands onChoose;
    /// @brief Commands run on a change.
    Commands onChange;
    /// @brief Whether several options can be chosen; `event` and `selected` are then lists. Only for a dropdown.
    bool multiple = false;
    /// @brief Whether the open list has a search line, and who filters. Only for a dropdown.
    SelectSearch search = SelectSearch::None;
    /// @brief The text shown for a chosen key the options lack, with `SelectSearch::Server`; with `multiple` a list of
    ///        texts in the order of `selected`.
    AnyHandle selectedLabel;
    /// @brief Commands run after each edit of the search text, with `event` the text; for `SelectSearch::Server`.
    Commands onSearch;
};

/// @brief A `select` node.
/// @param options The select.
/// @return The node.
[[nodiscard]] inline Node select(SelectOptions const& options) {
    detail::NodeWriter node{"select"};
    node.put("options", options.options)
        .put("selected", options.selected)
        .put("label", options.label)
        .put("style", options.style)
        .put("selectedLabel", options.selectedLabel)
        .put("onSearch", options.onSearch);
    if (options.multiple) {
        node.raw("multiple", true);
    }
    if (options.search != SelectSearch::None) {
        node.text("search", options.search == SelectSearch::Client ? "client" : "server");
    }
    if (options.onStale) {
        node.text("onStale", *options.onStale == OnStale::Clear ? "clear" : "keep");
    }
    return node.put("onChoose", options.onChoose).put("onChange", options.onChange).done();
}

/// @brief A `menu` node.
/// @param items The items.
/// @return The node.
[[nodiscard]] inline Node menu(std::vector<MenuItem> const& items) {
    Json::array_t array;
    array.reserve(items.size());
    for (MenuItem const& item : items) {
        array.push_back(detail::menuItem(item));
    }
    return detail::NodeWriter{"menu"}.raw("items", std::move(array)).done();
}

/// @brief Options of `menuButton`: the trigger.
struct MenuButtonOptions {
    /// @brief The trigger's text and accessible name; an icon-only trigger names itself with `.a11y(...)` instead.
    AnyHandle label;
    /// @brief An icon of the theme's icon map; `more` draws `⋯` when the map does not name it.
    std::string icon;
    /// @brief The trigger's emphasis, as a button's.
    ButtonEmphasis emphasis = ButtonEmphasis::Normal;
};

/// @brief A `menu` node with `style: button`: one button that opens the items as a popup.
/// @param options The trigger.
/// @param items   The items.
/// @return The node.
[[nodiscard]] inline Node menuButton(MenuButtonOptions const& options, std::vector<MenuItem> const& items) {
    Json::array_t array;
    array.reserve(items.size());
    for (MenuItem const& item : items) {
        array.push_back(detail::menuItem(item));
    }
    detail::NodeWriter writer{"menu"};
    writer.raw("items", std::move(array)).text("style", "button").put("label", options.label);
    if (!options.icon.empty()) {
        writer.text("icon", options.icon);
    }
    if (options.emphasis != ButtonEmphasis::Normal) {
        writer.text("emphasis", std::string{emphasisName(options.emphasis)});
    }
    return writer.done();
}

/// @brief One column track of a `grid`.
struct GridTrack {
    /// @brief The column's width: `content()`, `fixed(n)` or `stretch(w)`; absent stretches with weight 1.
    AnyHandle width;
    /// @brief Where a text's text and a label-width cell sit across the column: `Start`, `Center` or `End`; absent
    ///        writes no key, the start.
    std::optional<Align> align;
};

/// @brief Options of `column`, `row` and `grid`.
struct ContainerOptions {
    /// @brief The gap between children: a spacing step, 0 to `kMaxSpacingStep`.
    AnyHandle gap;
    /// @brief A grid's columns, sharing its width; adaptive layouts read `env("widthClass")`.
    AnyHandle columns;
    /// @brief A grid's column tracks, in place of `columns`; empty writes none.
    std::vector<GridTrack> tracks;
    /// @brief A grid's least column width in units, a literal 1 to 64: the grid shows as many of its `columns` as fit
    ///        that width, so its columns follow the room it is given. Needs `columns` above one; the loader refuses it
    ///        with `tracks`. Written by `grid` only.
    AnyHandle minColumnWidth;
    /// @brief Where the children sit across the axis; absent stretches them.
    std::optional<Align> align;
    /// @brief A row's or column's spare length along its axis; absent packs at the start. Not on a grid, whose
    ///        columns are sized by their count or tracks.
    std::optional<Justify> justify;
    /// @brief Whether a row's children continue on the next line when they do not fit. Only a `row` has it; the
    ///        loader refuses it on a `column`.
    bool wrap = false;
    /// @brief Whether a column, or a row that does not wrap, draws a rule between its children. The loader refuses it
    ///        on a row that wraps.
    bool divided = false;
    /// @brief The inset of the children from every edge of a `column` or `row`: a spacing step, 0 to
    ///        `kMaxSpacingStep`, or `padding(vertical, horizontal)`. Not on a grid.
    AnyHandle padding;
    /// @brief Whether a `column` or `row` insets its own content and so is the page's edge: when it is the screen's
    ///        shown root, the shell lays it at the page's edges and does not inset the page. Written for a grid too,
    ///        so the loader refuses it rather than the author silently losing it.
    bool pageEdge = false;
    /// @brief Whether the stack's first child continues the head's block: as the screen's shown root, the shell draws
    ///        its top bar on the `toolbarJoined` surface, with no rule under it, and the first child draws the rule
    ///        under the whole block. Needs `pageEdge`, since an inset page has a margin between it and the head; the
    ///        loader refuses it without. A `column` or `row`; written for a grid too, so the loader refuses it.
    bool headJoined = false;
    /// @brief A `column` or `row` that is the chosen entry of a list: a condition. While it holds, the stack draws the
    ///        accent's 3 px bar at its leading edge (inside its leading padding) and is a `Grouping` for assistive
    ///        technology; absent writes no key. Not on a grid.
    AnyHandle selected;
};

/// @brief A two-step padding for `ContainerOptions::padding`: the vertical step above and below, the horizontal step
///        at the sides, written as the constant list `{"lit": [vertical, horizontal]}`.
/// @param vertical   The step above and below, 0 to `kMaxSpacingStep`.
/// @param horizontal The step at the sides, 0 to `kMaxSpacingStep`.
/// @return The padding.
[[nodiscard]] inline AnyHandle padding(int vertical, int horizontal) {
    return AnyHandle{std::vector<std::int64_t>{vertical, horizontal}};
}

namespace detail {

/// @brief A row or column with its options.
/// @param kind     `row` or `column`.
/// @param children The children.
/// @param options  The gap and the alignment.
/// @return The node.
[[nodiscard]] inline Node stackNode(char const* kind, Nodes const& children, ContainerOptions const& options) {
    NodeWriter node{kind};
    node.put("children", children)
        .put("gap", options.gap)
        .put("padding", options.padding)
        .put("selected", options.selected);
    if (options.align) {
        node.text("align", alignName(*options.align));
    }
    if (options.justify) {
        node.text("justify", justifyName(*options.justify));
    }
    if (options.wrap) {
        // Written for a column too, so the loader refuses it rather than the author silently losing it.
        node.flag("wrap");
    }
    if (options.divided) {
        node.flag("divided");
    }
    if (options.pageEdge) {
        node.flag("pageEdge");
    }
    if (options.headJoined) {
        node.flag("headJoined");
    }
    return node.done();
}

}  // namespace detail

/// @brief A `column` node.
/// @param children The children.
/// @param options  The gap and the alignment.
/// @return The node.
[[nodiscard]] inline Node column(Nodes const& children, ContainerOptions const& options = {}) {
    return detail::stackNode("column", children, options);
}

/// @brief Options of `group`.
struct GroupOptions {
    /// @brief The legend: the group's caption and accessible name.
    AnyHandle label;
    /// @brief Whether the legend carries the required mark, a condition. The mark only: which of the children are
    ///        required is a check's to say.
    AnyHandle required;
    /// @brief A line under the children, read in order after them.
    AnyHandle description;
    /// @brief Messages shown under the group, as on an input; a check that targets the group adds its own.
    AnyHandle errors;
    /// @brief The gap between the legend, the children and the lines under them: a spacing step.
    AnyHandle gap;
};

/// @brief A `group` node: a labelled set of inputs, a fieldset with a legend.
/// @param children The inputs and whatever arranges them.
/// @param options  The legend, the mark, the description, the errors and the gap.
/// @return The node.
[[nodiscard]] inline Node group(Nodes const& children, GroupOptions const& options) {
    return detail::NodeWriter{"group"}
        .put("label", options.label)
        .put("required", options.required)
        .put("description", options.description)
        .put("errors", options.errors)
        .put("gap", options.gap)
        .put("children", children)
        .done();
}

/// @brief A `row` node.
/// @param children The children.
/// @param options  The gap and the alignment.
/// @return The node.
[[nodiscard]] inline Node row(Nodes const& children, ContainerOptions const& options = {}) {
    return detail::stackNode("row", children, options);
}

/// @brief Options of `actionBar`.
struct ActionBarOptions {
    /// @brief Where the buttons sit across the row; absent stretches them.
    std::optional<Align> align;
    /// @brief The spare length along the row; absent packs at the start.
    std::optional<Justify> justify;
    /// @brief Whether buttons that do not fit on one line continue on the next; refused in an overlay's footer.
    bool wrap = false;
};

/// @brief An `actionBar` node: a row of the actions of what holds it. Inside the content of a dialog or drawer, at any
///        depth, it is the overlay's footer; anywhere else it is a row where it is written. The buttons are the
///        theme's `actions.gap` apart (spacing step 2 while the theme sets none), so it takes no gap.
/// @param children The buttons.
/// @param options  Where they sit.
/// @return The node.
[[nodiscard]] inline Node actionBar(Nodes const& children, ActionBarOptions const& options = {}) {
    detail::NodeWriter node{"actionBar"};
    node.put("children", children);
    if (options.align) {
        node.text("align", detail::alignName(*options.align));
    }
    if (options.justify) {
        node.text("justify", detail::justifyName(*options.justify));
    }
    if (options.wrap) {
        node.flag("wrap");
    }
    return node.done();
}

/// @brief Options of `page`: the sheet's size and margins.
struct PageOptions {
    /// @brief The sheet's width, in millimetres.
    Mm width{};
    /// @brief The sheet's height, in millimetres.
    Mm height{};
    /// @brief The distances from the sheet's edges to the margin box that `Top` and `Bottom` regions follow.
    PageMargins margins{};
};

/// @brief A `page` node: a sheet of fixed physical size, drawn on the `paper` surface and displayed scaled down to the
///        width its container gives it, never up. It is named by `.a11y(…)`, which the accessibility rules require.
/// @param regions The regions, in the order they are drawn and read; each is a `pageRegion`.
/// @param options The sheet.
/// @return The node.
/// @throws std::invalid_argument when the sheet's size or margins are not valid (`PageGeometry::problem`).
[[nodiscard]] inline Node page(Nodes const& regions, PageOptions const& options) {
    PageGeometry const geometry{.width = options.width, .height = options.height, .margins = options.margins};
    if (std::optional<std::string> const problem = geometry.problem()) {
        throw std::invalid_argument{"morph::ui::author::page: " + *problem};
    }
    detail::NodeWriter node{"page"};
    node.raw("width", Json(static_cast<std::int64_t>(options.width.micrometres())))
        .raw("height", Json(static_cast<std::int64_t>(options.height.micrometres())));
    PageMargins const& margins = options.margins;
    if (margins == PageMargins{margins.top}) {
        if (margins.top != Mm{}) {
            node.raw("margins", Json(static_cast<std::int64_t>(margins.top.micrometres())));
        }
    } else {
        Json record = Json::object_t{};
        detail::put(record, "top", static_cast<std::int64_t>(margins.top.micrometres()));
        detail::put(record, "right", static_cast<std::int64_t>(margins.right.micrometres()));
        detail::put(record, "bottom", static_cast<std::int64_t>(margins.bottom.micrometres()));
        detail::put(record, "left", static_cast<std::int64_t>(margins.left.micrometres()));
        Json lit = Json::object_t{};
        detail::put(lit, "lit", std::move(record));
        node.raw("margins", std::move(lit));
    }
    return node.put("children", regions).done();
}

/// @brief Options of `pageRegion`: where on the sheet it lies.
struct RegionOptions {
    /// @brief `Top` and `Bottom` pin it to the margin box; `Offset` places its corner at `(x, y)` from the sheet's
    /// edge.
    PageAnchor anchor = PageAnchor::Top;
    /// @brief The distance from the sheet's left edge; only `Offset` takes one.
    Mm x{};
    /// @brief The distance from the sheet's top edge; only `Offset` takes one.
    Mm y{};
    /// @brief The width; absent is the margin box's (`Top`, `Bottom`) or the rest of it (`Offset`).
    std::optional<Mm> width;
    /// @brief The height; absent is the content's. A given height clips the content, and a clipped region is marked.
    std::optional<Mm> height;
};

/// @brief A `pageRegion` node: a rectangle of a sheet that holds its children as a column.
/// @param children The content, top to bottom.
/// @param options  Where it lies.
/// @return The node.
[[nodiscard]] inline Node pageRegion(Nodes const& children, RegionOptions const& options) {
    detail::NodeWriter node{"pageRegion"};
    node.text("anchor", options.anchor == PageAnchor::Top      ? "top"
                        : options.anchor == PageAnchor::Bottom ? "bottom"
                                                               : "offset");
    auto const length = [&node](char const* key, Mm value) {
        node.raw(key, Json(static_cast<std::int64_t>(value.micrometres())));
    };
    if (options.x != Mm{}) {
        length("x", options.x);
    }
    if (options.y != Mm{}) {
        length("y", options.y);
    }
    if (options.width) {
        length("width", *options.width);
    }
    if (options.height) {
        length("height", *options.height);
    }
    return node.put("children", children).done();
}

/// @brief A `localeScope` node: every `money`, `date`, `number`, `t` and other formatting inside it is written in the
///        scope's locale, and the session's locale is untouched. A scope is not a widget: it takes no common
///        properties, and the interpreter lowers it to a holder column.
/// @param children The content.
/// @param locale   The BCP 47 tag, such as a query's field; `null` or empty keeps the session's locale.
/// @return The node.
[[nodiscard]] inline Node localeScope(Nodes const& children, AnyHandle const& locale) {
    return detail::NodeWriter{"localeScope"}.put("locale", locale).put("children", children).done();
}

/// @brief A `grid` node.
/// @param children The children.
/// @param options  The gap, columns or tracks, and alignment; a `justify` or `selected` is written, and the loader
///                 refuses it.
/// @return The node.
/// @throws AuthoringError when @p options sets `padding`, `wrap`, `divided`, `pageEdge` or `headJoined`, which only a
///         row or column has: the loader ignores a key a node does not have, so written they would be lost silently.
[[nodiscard]] inline Node grid(Nodes const& children, ContainerOptions const& options = {}) {
    if (options.padding.present() || options.wrap || options.divided || options.pageEdge || options.headJoined) {
        throw AuthoringError{"a grid has no padding, wrap, divided, pageEdge or headJoined: only a row or column has"};
    }
    detail::NodeWriter node{"grid"};
    node.put("children", children)
        .put("gap", options.gap)
        .put("columns", options.columns)
        .put("minColumnWidth", options.minColumnWidth);
    if (!options.tracks.empty()) {
        Json::array_t tracks;
        tracks.reserve(options.tracks.size());
        for (GridTrack const& track : options.tracks) {
            Json part = Json::object_t{};
            if (track.width.present()) {
                detail::put(part, "width", track.width.json());
            }
            if (track.align) {
                detail::put(part, "align", detail::alignName(*track.align));
            }
            tracks.emplace_back(std::move(part));
        }
        node.raw("tracks", std::move(tracks));
    }
    if (options.align) {
        node.text("align", detail::alignName(*options.align));
    }
    if (options.justify) {
        node.text("justify", detail::justifyName(*options.justify));
    }
    node.put("selected", options.selected);
    return node.done();
}

/// @brief A `spacer` node.
/// @return The node.
[[nodiscard]] inline Node spacer() { return detail::NodeWriter{"spacer"}.done(); }

/// @brief Options of `panel`.
struct PanelOptions {
    /// @brief The title.
    AnyHandle title;
    /// @brief Nodes shown beside the title.
    Nodes header;
    /// @brief The padding.
    AnyHandle padding;
    /// @brief Whether the user may collapse it.
    AnyHandle collapsible;
    /// @brief Whether it is collapsed.
    AnyHandle collapsed;
    /// @brief Commands run on a collapse or expand.
    Commands onToggle;
};

/// @brief A `panel` node.
/// @param children The children.
/// @param options  The title, header and collapsing.
/// @return The node.
[[nodiscard]] inline Node panel(Nodes const& children, PanelOptions const& options = {}) {
    return detail::NodeWriter{"panel"}
        .put("title", options.title)
        .put("header", options.header)
        .put("padding", options.padding)
        .put("collapsible", options.collapsible)
        .put("collapsed", options.collapsed)
        .put("onToggle", options.onToggle)
        .put("children", children)
        .done();
}

/// @brief A `scroll` node.
/// @param children The children.
/// @param axis     The axis; absent for the kind's own.
/// @return The node.
[[nodiscard]] inline Node scroll(Nodes const& children, AnyHandle const& axis = {}) {
    return detail::NodeWriter{"scroll"}.put("axis", axis).put("children", children).done();
}

/// @brief The bars `pinned` keeps in view around its content.
struct PinnedOptions {
    /// @brief The nodes above the content, which stay at the top; none when empty.
    Nodes top;
    /// @brief The nodes below the content, which stay at the bottom, such as a bar of actions; none when empty.
    Nodes bottom;
    /// @brief The surface each bar is drawn on; empty draws the bars on the surface around them.
    std::string surface = "bar";
    /// @brief The page's inset, a spacing step: the shell's own, 4. The content and each bar's content are inset by
    ///        it, and the column is marked as the page's edge, so the shell does not inset the page around it. 0
    ///        writes the content as it is and bars padded by 2 on every side, and the shell insets the page.
    int inset = 4;
};

namespace detail {

/// @brief The condition under which a list of nodes shows something: the nodes' own `visible` conditions or-ed, when
///        every node has one.
/// @param nodes The nodes.
/// @return The condition; absent when a node has none, which always shows, or when the list is empty.
[[nodiscard]] inline AnyHandle anyShown(Nodes const& nodes) {
    AnyHandle shown;
    Json const list = nodes.json();
    for (Json const& item : std::get<Json::array_t>(list.data)) {
        auto const& members = std::get<Json::object_t>(item.data);
        auto const* const found = members.find("visible");
        if (found == members.end()) {
            return {};
        }
        AnyHandle const condition = AnyHandle::raw(found->second);
        shown = shown.present() ? AnyHandle::raw(call("or", {shown.json(), condition.json()})) : condition;
    }
    return shown;
}

/// @brief Whether any of the nodes has a `visible` condition.
/// @param nodes The nodes.
/// @return Whether one can hide.
[[nodiscard]] inline bool anyConditioned(Nodes const& nodes) {
    Json const items = nodes.json();
    return std::ranges::any_of(std::get<Json::array_t>(items.data), [](Json const& item) {
        return std::get<Json::object_t>(item.data).contains("visible");
    });
}

}  // namespace detail

/// @brief Content that scrolls between bars that stay in view: a divided column that stretches both ways, holding the
///        top bar, a vertical `scroll` that stretches in height around @p content, and the bottom bar. A bar is a
///        `column` of its nodes drawn on `PinnedOptions::surface` (the built-in `bar`: the theme's surface colour with
///        no border), so a rule separates it from the content; an empty list leaves its bar out, and a bar whose nodes
///        all have a `visible` condition shows while any of them does. The column spans the page: the content is
///        inset by `PinnedOptions::inset` inside the scroll, and each bar is padded by step 2 above and below and by
///        the inset at its sides, so a bar's surface and rule reach the page's edges and its content lines up with the
///        body's. When the top bar always shows (it has nodes, none with a `visible` condition) and the page is inset,
///        the column also says it `headJoined`: the bar continues the head's block, so the shell draws no rule
///        between them and the column's own rule under the bar is the block's. The scroll takes the column's spare
///        height, so the bars stay at the column's ends however long the
///        content is. Use it as a screen's root, which the workspace then lets fill the page.
/// @param content The content that scrolls.
/// @param options The bars.
/// @return The column.
[[nodiscard]] inline Node pinned(Nodes const& content, PinnedOptions const& options = {}) {
    std::vector<Node> children;
    bool const inset = options.inset > 0;
    // Each bar carries its list's catalog facts, so the column names every model and action it does.
    auto const bar = [&options, inset](Nodes const& nodes) {
        Node node = column(nodes, {.padding = inset ? padding(2, options.inset) : AnyHandle{2}});
        if (AnyHandle const shown = detail::anyShown(nodes); shown.present()) {
            node = node.visible(shown);
        }
        return options.surface.empty() ? node : node.surface(options.surface);
    };
    auto const present = [](Nodes const& nodes) { return !std::get<Json::array_t>(nodes.json().data).empty(); };
    if (present(options.top)) {
        children.push_back(bar(options.top));
    }
    children.push_back(
        scroll(inset ? Nodes{column(content, {.padding = options.inset})} : content).sizing(stretch(), stretch()));
    if (present(options.bottom)) {
        children.push_back(bar(options.bottom));
    }
    bool const joined = inset && present(options.top) && !detail::anyConditioned(options.top);
    return column(Nodes{children}, {.divided = true, .pageEdge = inset, .headJoined = joined})
        .sizing(stretch(), stretch());
}

/// @brief A scope's builder: declares on the scope and returns the nodes that read it.
using ScopeBuilder = std::function<Nodes(DeclScope&)>;

/// @brief A case of a `switch` node, a scope of its own.
class Case {
public:
    /// @brief A case.
    /// @param when     The value the `switch` value is compared with.
    /// @param children The nodes shown when it matches.
    Case(AnyHandle when, Nodes children) : _when{std::move(when)}, _children{std::move(children)} {}

    /// @brief A case that declares on its own scope.
    /// @param when    The value the `switch` value is compared with.
    /// @param builder Declares on the case's scope and returns its nodes.
    Case(AnyHandle when, ScopeBuilder const& builder) : _when{std::move(when)}, _children{builder(_scope)} {}

    /// @brief The case's JSON and the facts it names.
    /// @return The part.
    [[nodiscard]] Node part() const {
        Json json = Json::object_t{};
        detail::put(json, "when", _when.json());
        CatalogFacts facts = _scope.facts();
        facts.merge(_children.facts());
        if (!_scope.empty()) {
            Json decls = Json::object_t{};
            _scope.writeTo(decls);
            detail::put(json, "scope", std::move(decls));
        }
        if (!_children.empty()) {
            detail::put(json, "children", _children.json());
        }
        return Node{std::move(json), std::move(facts)};
    }

private:
    AnyHandle _when;
    DeclScope _scope;
    Nodes _children;
};

/// @brief A `switch` node: shows the first case whose `when` equals its value.
/// @param value    The value the cases are compared with.
/// @param cases    The cases.
/// @param fallback The nodes shown when no case matches.
/// @return The node.
[[nodiscard]] inline Node switchOn(AnyHandle const& value, std::vector<Case> const& cases,
                                   Nodes const& fallback = {}) {
    detail::NodeWriter node{"switch"};
    node.put("on", value);
    Json::array_t parts;
    parts.reserve(cases.size());
    for (Case const& item : cases) {
        Node const written = item.part();
        parts.push_back(written.json());
        node.facts(written.facts());
    }
    return node.raw("cases", std::move(parts)).put("default", fallback).done();
}

/// @brief The width class a screen lays out for: the client's `{"env": "widthClass"}`, and `expanded` where no
///        client sets it.
///
/// A screen draws a compact layout below 80 units and the expanded one otherwise; `medium` takes the expanded one
/// unless the screen switches on it itself.
/// @param screen The screen's scope.
/// @return The width class, a `let` named `widthClass`.
[[nodiscard]] inline AnyHandle widthClass(Scope& screen) {
    return screen.let("widthClass", coalesce({env("widthClass"), AnyHandle{"expanded"}}));
}

/// @brief The compact layout when @p width is `compact`, the expanded one otherwise.
/// @param width    The width class, as `widthClass` answers it.
/// @param compact  The compact layout.
/// @param expanded The expanded layout.
/// @return The switch.
[[nodiscard]] inline Node byWidth(AnyHandle const& width, Nodes compact, Nodes const& expanded) {
    return switchOn(width, {Case{"compact", std::move(compact)}}, expanded);
}

/// @brief A page of a `tabs` node.
struct Tab {
    /// @brief The tab's key, which `selected` and `onChoose` name; empty for none. Every tab has one when the node
    ///        gives `selected` or `onChoose`.
    std::string id;
    /// @brief The label; it may follow the data.
    AnyHandle label;
    /// @brief The page's nodes.
    Nodes children;
};

/// @brief Options of a `tabs` node.
struct TabsOptions {
    /// @brief The id of the tab shown, controlled: the user's pick comes back through `onChoose`, and the shown tab
    ///        follows this alone. Absent: the node keeps the user's pick itself.
    AnyHandle selected;
    /// @brief Commands run when the user picks a tab, with the tab's id as `event`.
    Commands onChoose;
    /// @brief The label of the menu that holds the tabs that do not fit in the bar; absent: `More`.
    AnyHandle moreLabel;
    /// @brief A spacing step, 0 to `kMaxSpacingStep`, written as a literal: the strip and its rule span the node's
    ///        width, the first tab starts this far in, and each page is padded by it on every side. A tabs node with
    ///        it can be a page's edge-to-edge root. 0 writes none.
    int inset = 0;
    /// @brief A spacing step, 0 to `kMaxSpacingStep`, written as a literal, that pads each page in place of `inset`.
    ///        A page that scrolls gives 0 and pads its own scrolled content, so that content's bleeding children reach
    ///        the scroll's edges. Absent pads the pages by `inset`.
    std::optional<int> pageInset;
    /// @brief The surface the strip, and nothing else, is drawn on, such as `"bar"`; empty draws it on the surface
    ///        around it.
    std::string stripSurface;
};

/// @brief A `tabs` node.
/// @param tabs    The pages.
/// @param options The tab shown and what a pick runs.
/// @return The node.
[[nodiscard]] inline Node tabs(std::vector<Tab> const& tabs, TabsOptions const& options = {}) {
    detail::NodeWriter node{"tabs"};
    Json::array_t parts;
    parts.reserve(tabs.size());
    for (Tab const& tab : tabs) {
        Json part = Json::object_t{};
        if (!tab.id.empty()) {
            detail::put(part, "id", tab.id);
        }
        detail::put(part, "label", tab.label.json());
        detail::put(part, "children", tab.children.json());
        node.facts(tab.children.facts());
        parts.push_back(std::move(part));
    }
    return node.raw("tabs", std::move(parts))
        .put("selected", options.selected)
        .put("onChoose", options.onChoose)
        .put("moreLabel", options.moreLabel)
        .put("inset", options.inset != 0 ? AnyHandle{options.inset} : AnyHandle{})
        .put("pageInset", options.pageInset ? AnyHandle{*options.pageInset} : AnyHandle{})
        .text("stripSurface", options.stripSurface)
        .done();
}

/// @brief Options of `dialog` and `drawer`.
struct DialogOptions {
    /// @brief The title: the accessible name.
    AnyHandle title;
    /// @brief A line under the title, in the head, ruled off from the body: the accessible description.
    AnyHandle description;
    /// @brief The description as runs (`spans`), shown in place of `description` by a client that knows them, and the
    ///        accessible description by their characters; `description` beside it is what an older client shows.
    AnyHandle descriptionSpans;
    /// @brief Whether it is open; absent for `open` and `close` commands alone.
    AnyHandle open;
    /// @brief When its element errors show.
    std::optional<ShowErrors> showErrors;
    /// @brief A drawer's side, `start` or `end`.
    AnyHandle side;
    /// @brief Commands run on Enter.
    Commands defaultAction;
    /// @brief Commands run on Escape.
    Commands cancel;
    /// @brief Commands run when the user dismisses it.
    Commands onDismiss;
    /// @brief The buttons of its footer, run in its scope; each id once.
    std::vector<ActionButtonOptions> actions;
    /// @brief A dialog's condition for being drawn as a sheet that fills the window, such as
    ///        `eq(env("widthClass"), "compact")`; a drawer takes none.
    AnyHandle sheet;
    /// @brief The label of the dismiss control of a sheet or of `closeButton`; absent is "Close". Only with one of
    ///        them.
    AnyHandle dismissLabel;
    /// @brief A short muted note on the title's row, against the trailing edge.
    AnyHandle headNote;
    /// @brief A short muted note leading in the footer's row, opposite the actions.
    AnyHandle footerNote;
    /// @brief A condition: while true a dismiss control, labelled `dismissLabel`, is drawn on the title's row. A
    ///        sheet's head holds one already, so it adds nothing while `sheet` holds.
    AnyHandle closeButton;
};

namespace detail {

/// @brief A dialog or drawer.
/// @param kind    `dialog` or `drawer`.
/// @param element Its element.
/// @param options Its options.
/// @param builder Declares on its scope and returns its children.
/// @return The node.
[[nodiscard]] inline Node dialogNode(std::string_view kind, Element const& element, DialogOptions const& options,
                                     ScopeBuilder const& builder) {
    DeclScope scope;
    Nodes const children = builder(scope);
    NodeWriter node{kind};
    node.text("id", element.name())
        .put("title", options.title)
        .put("description", options.description)
        .put("descriptionSpans", options.descriptionSpans)
        .put("open", options.open);
    if (options.showErrors) {
        node.text("showErrors", showErrorsName(*options.showErrors));
    }
    if (!options.actions.empty()) {
        Json::array_t actions;
        actions.reserve(options.actions.size());
        for (ActionButtonOptions const& action : options.actions) {
            actions.push_back(actionButton(action));
        }
        node.raw("actions", std::move(actions));
    }
    return node.put("side", options.side)
        .put("sheet", options.sheet)
        .put("dismissLabel", options.dismissLabel)
        .put("headNote", options.headNote)
        .put("footerNote", options.footerNote)
        .put("closeButton", options.closeButton)
        .scope(scope)
        .put("children", children)
        .put("default", options.defaultAction)
        .put("cancel", options.cancel)
        .put("onDismiss", options.onDismiss)
        .done();
}

}  // namespace detail

/// @brief A `dialog` node, a scope of its own; `open` and `close` name it by its element.
/// @param element  The dialog's element.
/// @param children The children.
/// @param options  The title and command lists.
/// @return The node.
[[nodiscard]] inline Node dialog(Element const& element, Nodes const& children, DialogOptions const& options = {}) {
    return detail::dialogNode("dialog", element, options, [&children](DeclScope&) { return children; });
}

/// @brief A `dialog` node that declares on its own scope.
/// @param element The dialog's element.
/// @param options The title and command lists.
/// @param builder Declares on the dialog's scope and returns its children.
/// @return The node.
[[nodiscard]] inline Node dialog(Element const& element, DialogOptions const& options, ScopeBuilder const& builder) {
    return detail::dialogNode("dialog", element, options, builder);
}

/// @brief A `drawer` node, a scope of its own.
/// @param element  The drawer's element.
/// @param children The children.
/// @param options  The title, side and command lists.
/// @return The node.
[[nodiscard]] inline Node drawer(Element const& element, Nodes const& children, DialogOptions const& options = {}) {
    return detail::dialogNode("drawer", element, options, [&children](DeclScope&) { return children; });
}

/// @brief A `busy` node.
/// @param active Whether it shows.
/// @param label  Its label.
/// @return The node.
[[nodiscard]] inline Node busy(AnyHandle const& active, AnyHandle const& label = {}) {
    return detail::NodeWriter{"busy"}.put("active", active).put("label", label).done();
}

/// @brief Options of `forEach`.
struct ForEachOptions {
    /// @brief The row key, read in the row scope.
    AnyHandle key;
    /// @brief The axis.
    AnyHandle axis;
    /// @brief The gap between rows: a spacing step, 0 to `kMaxSpacingStep`.
    AnyHandle gap;
    /// @brief Whether a horizontal `forEach`'s rows continue on the next line when they do not fit.
    bool wrap = false;
    /// @brief Whether a vertical `forEach` draws a rule between its rows.
    bool divided = false;
};

/// @brief A `forEach` node: its children once per row, each row a scope of its own.
/// @param rows    The list.
/// @param options The key, axis and gap.
/// @param builder Declares on a row's scope and returns its nodes.
/// @return The node.
[[nodiscard]] inline Node forEach(AnyHandle const& rows, ForEachOptions const& options, ScopeBuilder const& builder) {
    DeclScope scope;
    Nodes const children = builder(scope);
    detail::NodeWriter node{"forEach"};
    node.put("rows", rows).put("key", options.key).put("axis", options.axis).put("gap", options.gap);
    if (options.wrap) {
        node.flag("wrap");
    }
    if (options.divided) {
        node.flag("divided");
    }
    return node.scope(scope).put("children", children).done();
}

/// @brief Options of `tree`.
struct TreeOptions {
    /// @brief The row key, read in the row scope; absent takes the row's `id`, else the row.
    AnyHandle key;
    /// @brief The child rows of a row: a list, read in the row scope; absent gives a row no children.
    AnyHandle nested;
    /// @brief The keys of the open rows, a list; rows open only as it lists them.
    AnyHandle expanded;
    /// @brief The key of the selected row.
    AnyHandle selected;
    /// @brief The accessible name.
    AnyHandle label;
    /// @brief Commands run when a row is opened or closed, with `{key, open}` as `event`; needs `expanded`.
    Commands onToggle;
    /// @brief Commands run when a row is selected, with its key as `event`.
    Commands onSelect;
    /// @brief Commands run when a row is moved, with `{key, target, position}` as `event`; its presence lets rows be
    ///        dragged and moved from the keyboard.
    Commands onMove;
};

/// @brief A `tree` node: its children once per visible row, each row a scope of its own.
/// @param rows    The top-level rows.
/// @param options The key, the child rows, the open keys, the selection and the events.
/// @param builder Declares on a row's scope and returns the nodes that draw the row.
/// @return The node.
[[nodiscard]] inline Node tree(AnyHandle const& rows, TreeOptions const& options, ScopeBuilder const& builder) {
    DeclScope scope;
    Nodes const children = builder(scope);
    return detail::NodeWriter{"tree"}
        .put("rows", rows)
        .put("nested", options.nested)
        .put("key", options.key)
        .put("expanded", options.expanded)
        .put("selected", options.selected)
        .put("label", options.label)
        .put("onToggle", options.onToggle)
        .put("onSelect", options.onSelect)
        .put("onMove", options.onMove)
        .scope(scope)
        .put("children", children)
        .done();
}

/// @brief A column of a `table`.
struct TableColumn {
    /// @brief The column's id, which a `columns` customization point names.
    std::string name;
    /// @brief The header label.
    AnyHandle label;
    /// @brief The width. A stretch column starts from its content, and its weight shares only the width the content
    ///        leaves.
    AnyHandle width;
    /// @brief The column's text role; absent writes no key, `Normal`. A `mono` role also makes a `fixed(n)` width
    ///        count n monospace characters, plus the cell padding, even when the column has its own `cell`.
    AnyHandle role;
    /// @brief Where a cell's text, or a label-width cell, sits across the column, and the header label with it:
    ///        `Start`, `Center` or `End`; absent writes no key, the start. `Stretch` writes `stretch`, which the
    ///        loader refuses.
    std::optional<Align> align;
    /// @brief Where a cell sits down its row: `Start`, `Center` or `End`; absent writes no key and takes the table's
    ///        `valign`, else the centre.
    std::optional<Align> valign;
    /// @brief The cell, read in the row scope.
    Nodes cell;
    /// @brief Whether a click on the header sorts the table by the column; the column needs a `name`.
    bool sortable = false;
    /// @brief The value a sortable column orders the rows by, read per row as `key` is; absent: the row's field
    ///        named by the column's `name`.
    AnyHandle sortBy;
    /// @brief Whether the column's text cells may break across lines; `false` draws each on one line, cut at the
    ///        column's width with an ellipsis, and writes `wrap: false`.
    bool wrap = true;
    /// @brief Whether a stretch column may be narrower than its header, cutting header and cells with an ellipsis,
    ///        instead of the table scrolling sideways, and gives up its width before the other stretch columns;
    ///        writes `shrink: true`. It needs a stretch `width`.
    bool shrink = false;
    /// @brief Whether a column with a `name` draws a filter button on its header and offers "Filter…" in its menu;
    ///        `false` writes `filterable: false`, for a column the design gives no filter.
    bool filterable = true;
};

/// @brief Columns from cells alone, without ids or labels.
/// @param cells The cells, one per column.
/// @return The columns.
[[nodiscard]] inline std::vector<TableColumn> cells(std::vector<Node> const& cells) {
    std::vector<TableColumn> columns;
    columns.reserve(cells.size());
    for (Node const& cell : cells) {
        columns.push_back(TableColumn{.name = {}, .label = {}, .width = {}, .cell = Nodes{cell}});
    }
    return columns;
}

/// @brief How a table's selection works.
enum class Selection : std::uint8_t {
    None,      ///< No selection.
    Single,    ///< One row.
    Multiple,  ///< Several rows.
};

/// @brief Where a model-backed table sorts, filters and pages.
enum class TableMode : std::uint8_t {
    Client,  ///< In the client, over every row. No table serves it: a document that asks for it is refused.
    Server,  ///< In the server, through the action's table query.
};

/// @brief A table's groups: a heading row before each run of adjacent rows that share a value.
struct TableGroup {
    /// @brief The value the rows are grouped by, read per row as `key` is.
    AnyHandle by;
    /// @brief The heading row's content, read in a row scope whose row is the group's run record (`key`, `count`,
    ///        `first`, `last`, `items`).
    Nodes heading;
};

/// @brief Options of `table` and `dataTable`.
struct TableOptions {
    /// @brief The row key, read in the row scope.
    AnyHandle key;
    /// @brief The columns; a model-backed table derives them from the row type when none are given.
    std::vector<TableColumn> columns;
    /// @brief Whether the header row is drawn. Several tables sharing one visual header set this `false` on every
    ///        instance but the first.
    bool showHeader = true;
    /// @brief Below this many rows, every row's widget stays realized regardless of scroll position; a backend
    ///        that cannot virtualize ignores this and `virtualizeOverscan` both.
    std::size_t virtualizeThreshold = 2000;
    /// @brief How many rows beyond the visible range, on each side, keep a realized widget.
    std::size_t virtualizeOverscan = 10;
    /// @brief How many rows the user can select; absent writes no key, none.
    std::optional<Selection> selectionMode;
    /// @brief The selected rows' keys, a list: bound, the table shows it and nothing else, and a user's change
    ///        comes back only through `onSelectionChange`. Absent: the table keeps the user's selection itself.
    AnyHandle selection;
    /// @brief Commands run after each user change of the selection, with `event` the new list of keys.
    Commands onSelectionChange;
    /// @brief Whether the table draws its selection as a leading column of check boxes under a select-all box; only
    ///        with `Selection::Multiple`.
    bool selectColumn = false;
    /// @brief The select-all box's accessible name; absent: `"Select all"`.
    AnyHandle selectAllLabel;
    /// @brief Each row's accessible name, which its select box carries, read in the row scope; absent: the row's key.
    AnyHandle rowLabel;
    /// @brief Where a model-backed table works; ignored by a table over rows.
    std::optional<TableMode> mode;
    /// @brief The sort, a list of `sortKey`s, most significant first: bound, the table shows it and a header click
    ///        comes back only through `onSortChange`. Absent: the table keeps the user's sort itself. A model-backed
    ///        table's engine reads it as its own.
    AnyHandle sort;
    /// @brief Commands run after a header click asks to sort, with `event` the new sort.
    Commands onSortChange;
    /// @brief How many rows a page holds, a positive integer; absent, the table does not page.
    AnyHandle pageSize;
    /// @brief The page shown, from 0; needs `pageSize`; absent, the first page.
    AnyHandle page;
    /// @brief A heading row before each group of adjacent rows; absent, none.
    std::optional<TableGroup> group;
    /// @brief The filters.
    AnyHandle filters;
    /// @brief A row's tone, read in the row scope.
    AnyHandle rowTone;
    /// @brief A row's spans, read in the row scope: a list of `{column, rows}` records, `column` a column's id and
    ///        `rows` an integer from 1 counting the row itself; the cells they name cover the rows below. Absent,
    ///        none.
    AnyHandle rowSpans;
    /// @brief The key a linked chart highlights.
    AnyHandle highlightKey;
    /// @brief Commands run when a row is activated, in its row scope.
    Commands onActivate;
    /// @brief Shown instead of the table while its rows are an empty list, in the table's scope; empty shows the
    ///        table always.
    Nodes empty;
    /// @brief Where every cell sits down its row, for each column that gives no `valign`; absent writes no key, the
    ///        centre.
    std::optional<Align> valign;
};

namespace detail {

/// @brief A table column part: the keys the column gives, each written only when present.
/// @param column The column.
/// @return The part's JSON.
[[nodiscard]] inline Json columnPart(TableColumn const& column) {
    Json part = Json::object_t{};
    if (!column.name.empty()) {
        detail::put(part, "id", column.name);
    }
    if (column.label.present()) {
        detail::put(part, "label", column.label.json());
    }
    if (column.width.present()) {
        detail::put(part, "width", column.width.json());
    }
    if (column.role.present()) {
        detail::put(part, "role", column.role.json());
    }
    if (column.align) {
        detail::put(part, "align", detail::alignName(*column.align));
    }
    if (column.valign) {
        detail::put(part, "valign", detail::alignName(*column.valign));
    }
    if (column.sortable) {
        detail::put(part, "sortable", true);
    }
    if (!column.wrap) {
        detail::put(part, "wrap", false);
    }
    if (column.shrink) {
        detail::put(part, "shrink", true);
    }
    if (!column.filterable) {
        detail::put(part, "filterable", false);
    }
    if (column.sortBy.present()) {
        detail::put(part, "sortBy", column.sortBy.json());
    }
    if (!column.cell.empty()) {
        detail::put(part, "cell", column.cell.json());
    }
    return part;
}

/// @brief Writes a table's options after its source.
/// @param node    The table so far.
/// @param options The options.
/// @param scope   The row scope.
/// @param columns The columns.
/// @return The node.
[[nodiscard]] inline Node tableNode(NodeWriter& node, TableOptions const& options, DeclScope const& scope,
                                    std::vector<TableColumn> const& columns) {
    static constexpr std::array<char const*, 3> kSelections = {"none", "single", "multiple"};
    node.put("key", options.key);
    if (!columns.empty()) {
        Json::array_t parts;
        parts.reserve(columns.size());
        for (TableColumn const& column : columns) {
            if (!column.cell.empty()) {
                node.facts(column.cell.facts());
            }
            parts.push_back(columnPart(column));
        }
        node.raw("columns", std::move(parts));
    }
    if (options.group) {
        node.facts(options.group->heading.facts());
        Json part = Json::object_t{};
        detail::put(part, "by", options.group->by.json());
        detail::put(part, "heading", options.group->heading.json());
        node.raw("group", std::move(part));
    }
    if (options.selectionMode) {
        node.raw("selectionMode", std::string{kSelections.at(static_cast<std::size_t>(*options.selectionMode))});
    }
    node.put("selection", options.selection).put("onSelectionChange", options.onSelectionChange);
    if (options.selectColumn) {
        node.raw("selectColumn", true);
    }
    node.put("selectAllLabel", options.selectAllLabel).put("rowLabel", options.rowLabel);
    if (!options.showHeader) {
        node.raw("showHeader", false);
    }
    if (options.valign) {
        node.raw("valign", detail::alignName(*options.valign));
    }
    if (options.virtualizeThreshold != 2000) {
        // The largest count, for never, is written as the largest document integer, which is as far out of reach.
        node.raw("virtualizeThreshold", static_cast<std::int64_t>(std::min<std::uint64_t>(
                                            options.virtualizeThreshold, std::numeric_limits<std::int64_t>::max())));
    }
    if (options.virtualizeOverscan != 10) {
        node.raw("virtualizeOverscan", static_cast<std::int64_t>(std::min<std::uint64_t>(
                                           options.virtualizeOverscan, std::numeric_limits<std::int64_t>::max())));
    }
    return node.put("sort", options.sort)
        .put("onSortChange", options.onSortChange)
        .put("pageSize", options.pageSize)
        .put("page", options.page)
        .put("filters", options.filters)
        .put("rowTone", options.rowTone)
        .put("rowSpans", options.rowSpans)
        .put("highlightKey", options.highlightKey)
        .put("onActivate", options.onActivate)
        .put("empty", options.empty)
        .scope(scope)
        .done();
}

}  // namespace detail

/// @brief A `table` over a list, with the columns in its options.
/// @param rows    The rows.
/// @param options The key, columns, selection and command lists.
/// @return The node.
[[nodiscard]] inline Node table(AnyHandle const& rows, TableOptions const& options) {
    detail::NodeWriter node{"table"};
    node.put("rows", rows);
    return detail::tableNode(node, options, DeclScope{}, options.columns);
}

/// @brief A `table` over a list whose rows declare on their own scope.
/// @param rows    The rows.
/// @param options The key, selection and command lists.
/// @param builder Declares on a row's scope and returns the columns.
/// @return The node.
[[nodiscard]] inline Node table(AnyHandle const& rows, TableOptions const& options,
                                std::function<std::vector<TableColumn>(DeclScope&)> const& builder) {
    DeclScope scope;
    std::vector<TableColumn> const columns = builder(scope);
    detail::NodeWriter node{"table"};
    node.put("rows", rows);
    return detail::tableNode(node, options, scope, columns);
}

/// @brief A `table` declared from a model's list action (spec 7): the client derives its columns from the row type
///        and the table engine sorts, filters, selects and pages.
/// @tparam Action The list action.
/// @tparam Model  The model type of the alias; it must run the action.
/// @param model   The alias.
/// @param body    The action's own parameters.
/// @param options The mode, selection, columns and command lists.
/// @return The node.
template <typename Action, typename Model>
    requires Runs<Model, Action>
[[nodiscard]] Node dataTable(ModelHandle<Model> const& model, Body<Action> const& body,
                             TableOptions const& options = {}) {
    CatalogFacts facts;
    facts.action<Model, Action>();
    detail::NodeWriter node{"table"};
    node.text("model", model.alias()).text("action", std::string{::morph::model::ActionTraits<Action>::typeId()});
    if (!body.empty()) {
        node.raw("body", body.json());
    }
    if (options.mode) {
        node.raw("mode", std::string{*options.mode == TableMode::Server ? "server" : "client"});
    }
    node.facts(facts);
    return detail::tableNode(node, options, DeclScope{}, options.columns);
}

/// @brief A `table` declared from a model's list action that takes no parameters of its own.
/// @tparam Action The list action.
/// @tparam Model  The model type of the alias; it must run the action.
/// @param model   The alias.
/// @param options The mode, selection, columns and command lists.
/// @return The node.
template <typename Action, typename Model>
    requires Runs<Model, Action>
[[nodiscard]] Node dataTable(ModelHandle<Model> const& model, TableOptions const& options = {}) {
    return dataTable<Action>(model, Body<Action>{}, options);
}

/// @brief A `dateTimeInput` node.
/// @param value   The value.
/// @param label   The label.
/// @param commit  Commands run on a commit.
/// @return The node.
[[nodiscard]] inline Node dateTimeInput(AnyHandle const& value, AnyHandle const& label, Commands const& commit = {}) {
    return detail::NodeWriter{"dateTimeInput"}.put("value", value).put("label", label).put("onCommit", commit).done();
}

/// @brief Options of `dateTimeInput`.
struct DateTimeInputOptions {
    /// @brief The value.
    AnyHandle value;
    /// @brief The label: the accessible name.
    AnyHandle label;
    /// @brief The input mode, `date` or `dateTime`, the default.
    AnyHandle mode;
    /// @brief Commands run on every edit.
    Commands onChange;
    /// @brief Commands run on a commit.
    Commands onCommit;
};

/// @brief A `dateTimeInput` node.
/// @param options The input.
/// @return The node.
[[nodiscard]] inline Node dateTimeInput(DateTimeInputOptions const& options) {
    return detail::NodeWriter{"dateTimeInput"}
        .put("value", options.value)
        .put("label", options.label)
        .put("mode", options.mode)
        .put("onChange", options.onChange)
        .put("onCommit", options.onCommit)
        .done();
}

/// @brief Options of `slider`.
struct SliderOptions {
    /// @brief The value.
    AnyHandle value;
    /// @brief The label: the accessible name.
    AnyHandle label;
    /// @brief The minimum.
    AnyHandle min;
    /// @brief The maximum.
    AnyHandle max;
    /// @brief The step.
    AnyHandle step;
    /// @brief Commands run on a change.
    Commands onChange;
    /// @brief Commands run on a commit.
    Commands onCommit;
};

/// @brief A `slider` node.
/// @param options The slider.
/// @return The node.
[[nodiscard]] inline Node slider(SliderOptions const& options) {
    return detail::NodeWriter{"slider"}
        .put("value", options.value)
        .put("label", options.label)
        .put("min", options.min)
        .put("max", options.max)
        .put("step", options.step)
        .put("onChange", options.onChange)
        .put("onCommit", options.onCommit)
        .done();
}

/// @brief Options of `image`.
struct ImageOptions {
    /// @brief The file: a file reference, or inline bytes under `from` `bytes`.
    AnyHandle file;
    /// @brief `ref`, the default, or `bytes`.
    AnyHandle from;
    /// @brief The media type of inline bytes.
    AnyHandle type;
    /// @brief The text alternative; `""` marks the image decorative.
    AnyHandle alt;
    /// @brief `contain`, the default, `cover`, `width` or `none`.
    AnyHandle fit;
    /// @brief The factor `width` and `none` multiply the size by.
    AnyHandle scale;
    /// @brief The clickable regions: a list of `{id, x, y, width, height, label}` records, in image pixels.
    AnyHandle regions;
    /// @brief The id of the region drawn highlighted.
    AnyHandle selectedRegion;
    /// @brief Commands run when a region is pressed, with its id as `event`.
    Commands onRegion;
    /// @brief Commands run when the pointer or the keyboard comes to a region, with its id as `event`, and with `null`
    ///        once neither is on one.
    Commands onRegionHover;
    /// @brief Commands run when a press hits no region.
    Commands onClick;
};

/// @brief An `image` node.
/// @param options The image.
/// @return The node.
[[nodiscard]] inline Node image(ImageOptions const& options) {
    return detail::NodeWriter{"image"}
        .put("file", options.file)
        .put("from", options.from)
        .put("type", options.type)
        .put("alt", options.alt)
        .put("fit", options.fit)
        .put("scale", options.scale)
        .put("regions", options.regions)
        .put("selectedRegion", options.selectedRegion)
        .put("onRegion", options.onRegion)
        .put("onRegionHover", options.onRegionHover)
        .put("onClick", options.onClick)
        .done();
}

/// @brief Options of `colorInput`.
struct ColorInputOptions {
    /// @brief The colour, `#rrggbb`.
    AnyHandle value;
    /// @brief The label: the accessible name.
    AnyHandle label;
    /// @brief The swatches: a list of `#rrggbb` texts or `{color, label}` records.
    AnyHandle swatches;
    /// @brief Commands run on a change, with the colour as `event`.
    Commands onChange;
    /// @brief Commands run on a commit, with the colour as `event`.
    Commands onCommit;
};

/// @brief A `colorInput` node.
/// @param options The colour input.
/// @return The node.
[[nodiscard]] inline Node colorInput(ColorInputOptions const& options) {
    return detail::NodeWriter{"colorInput"}
        .put("value", options.value)
        .put("label", options.label)
        .put("swatches", options.swatches)
        .put("onChange", options.onChange)
        .put("onCommit", options.onCommit)
        .done();
}

/// @brief Options of `filePicker`.
struct FilePickerOptions {
    /// @brief The label: the accessible name.
    AnyHandle label;
    /// @brief `open` or `save`.
    AnyHandle mode;
    /// @brief Commands run with the picked files as `event`.
    Commands onPick;
};

/// @brief A `filePicker` node.
/// @param options The picker.
/// @return The node.
[[nodiscard]] inline Node filePicker(FilePickerOptions const& options) {
    return detail::NodeWriter{"filePicker"}
        .put("label", options.label)
        .put("mode", options.mode)
        .put("onPick", options.onPick)
        .done();
}

/// @brief The action of a `banner` or `emptyState`.
struct ActionPart {
    /// @brief The label.
    AnyHandle label;
    /// @brief Commands run when it is chosen.
    Commands onClick;
};

namespace detail {

/// @brief Writes an action part.
/// @param node   The node.
/// @param action The action; absent leaves it out.
inline void actionPart(NodeWriter& node, std::optional<ActionPart> const& action) {
    if (!action) {
        return;
    }
    Json part = Json::object_t{};
    if (action->label.present()) {
        detail::put(part, "label", action->label.json());
    }
    if (!action->onClick.empty()) {
        detail::put(part, "onClick", action->onClick.json());
    }
    node.raw("action", std::move(part));
}

}  // namespace detail

/// @brief Options of `banner`.
struct BannerOptions {
    /// @brief The tone.
    AnyHandle tone;
    /// @brief The text; beside `spans`, what a client that does not know spans draws.
    AnyHandle text;
    /// @brief The text as runs (`spans`), shown in place of `text` by a client that knows them.
    AnyHandle spans;
    /// @brief Whether the user may dismiss it.
    AnyHandle dismissible;
    /// @brief Its action.
    std::optional<ActionPart> action;
    /// @brief Commands run when it is dismissed.
    Commands onDismiss;
    /// @brief How the action is drawn; `Ghost` writes no key. `Link` draws it inside the message, at the run
    ///        `actionRun` makes in `spans`, else after the message.
    BannerActionStyle actionStyle = BannerActionStyle::Ghost;
    /// @brief Whether the action takes a line of its own under the message, as wide as the banner. Not with `Link`.
    bool actionStretch = false;
};

/// @brief A `banner` node.
/// @param options The banner.
/// @return The node.
[[nodiscard]] inline Node banner(BannerOptions const& options) {
    detail::NodeWriter node{"banner"};
    node.put("tone", options.tone)
        .put("text", options.text)
        .put("spans", options.spans)
        .put("dismissible", options.dismissible);
    detail::actionPart(node, options.action);
    if (options.actionStyle != BannerActionStyle::Ghost) {
        node.text("actionStyle", std::string{bannerActionStyleName(options.actionStyle)});
    }
    if (options.actionStretch) {
        node.flag("actionStretch");
    }
    return node.put("onDismiss", options.onDismiss).done();
}

/// @brief A `badge` node.
/// @param text  The text.
/// @param tone  The tone.
/// @param icon  An icon.
/// @param style Filled, the default, which writes no key; outlined: the surface's fill with the tone's colour as
///              border and text; or quiet: the surface's fill with the control border and the muted text colour.
/// @return The node.
[[nodiscard]] inline Node badge(AnyHandle const& text, AnyHandle const& tone = {}, AnyHandle const& icon = {},
                                BadgeStyle style = BadgeStyle::Filled) {
    detail::NodeWriter node{"badge"};
    node.put("tone", tone).put("text", text).put("icon", icon);
    if (style != BadgeStyle::Filled) {
        node.text("style", style == BadgeStyle::Quiet ? "quiet" : "outline");
    }
    return node.done();
}

/// @brief Options of a `badge` that may be removed.
struct BadgeOptions {
    /// @brief The label.
    AnyHandle text;
    /// @brief The tone.
    AnyHandle tone;
    /// @brief An icon of the theme's icon map.
    AnyHandle icon;
    /// @brief Commands run when the user removes the badge; given, the badge draws a remove control and takes the
    ///        focus.
    Commands onRemove;
    /// @brief The remove control's accessible name; absent: `Remove ` and the text.
    AnyHandle removeLabel;
    /// @brief Filled, the default, which writes no key; outlined: the surface's fill, with the tone's outline colour
    ///        as border and its colour as text; or quiet: the surface's fill with the control border and the muted
    ///        text colour.
    BadgeStyle style = BadgeStyle::Filled;
    /// @brief The badge's outline; `Default` writes no key.
    ControlShape shape = ControlShape::Default;
    /// @brief Whether the label is drawn in the `mono` text role's face.
    bool mono = false;
};

/// @brief A `badge` node with its options.
/// @param options The text, tone, icon, style, shape, and what removing it does.
/// @return The node.
[[nodiscard]] inline Node badge(BadgeOptions const& options) {
    detail::NodeWriter node{"badge"};
    node.put("tone", options.tone).put("text", options.text).put("icon", options.icon);
    if (options.style != BadgeStyle::Filled) {
        node.text("style", options.style == BadgeStyle::Quiet ? "quiet" : "outline");
    }
    if (options.shape != ControlShape::Default) {
        node.text("shape", std::string{shapeName(options.shape)});
    }
    if (options.mono) {
        node.flag("mono");
    }
    return node.put("onRemove", options.onRemove).put("removeLabel", options.removeLabel).done();
}

/// @brief A `progress` node.
/// @param value The fraction from 0 to 1; `null` is indeterminate.
/// @param label The label.
/// @return The node.
[[nodiscard]] inline Node progress(AnyHandle const& value, AnyHandle const& label = {}) {
    return detail::NodeWriter{"progress"}.put("value", value).put("label", label).done();
}

/// @brief A `steps` node.
/// @param items    The steps, `[{label, state, detail}]`; `detail` is an optional muted second line.
/// @param current  The current step.
/// @param labelled Whether the labels are drawn, a condition; absent draws them. Unlabelled, the steps still carry
///                 their labels, details and states as accessible names.
/// @return The node.
[[nodiscard]] inline Node steps(AnyHandle const& items, AnyHandle const& current = {},
                                AnyHandle const& labelled = {}) {
    return detail::NodeWriter{"steps"}.put("items", items).put("current", current).put("labelled", labelled).done();
}

/// @brief One step of a `stepper`.
struct StepperStep {
    /// @brief The step's name in the indicator.
    std::string label;
    /// @brief What the step shows while it is the current one.
    Nodes children;
    /// @brief Whether Continue may leave the step, a condition; absent always may.
    AnyHandle canContinue;
    /// @brief The element Continue focuses while the step cannot continue, such as the field that blocks it; it may
    ///        be declared in the step's own children. None when absent.
    std::optional<Element> blocking;
    /// @brief Commands Continue runs while the step cannot continue, before it focuses `blocking`.
    Commands onBlocked;
    /// @brief Continue's text while this step is the current one; absent, the options' `continueLabel`, or
    ///        `finishLabel` on the last step.
    std::optional<std::string> continueLabel;
};

/// @brief Options of a `stepper`.
struct StepperOptions {
    /// @brief The `int` state holding the current step, from 0.
    Handle<std::int64_t> step;
    /// @brief The steps, in order.
    std::vector<StepperStep> steps;
    /// @brief Back's text.
    std::string backLabel = "Back";
    /// @brief Continue's text on every step but the last.
    std::string continueLabel = "Continue";
    /// @brief Continue's text on the last step.
    std::string finishLabel = "Finish";
    /// @brief What Continue runs on the last step, when it may continue.
    Commands onFinish;
    /// @brief Footer nodes between Back and Continue, such as a Save draft button.
    Nodes extra;
    /// @brief Whether the indicator shows the steps' labels, or only their marks, a condition; absent shows them.
    AnyHandle labelled;
    /// @brief Whether Continue stretches to the footer's spare width, with no spacer before the extra nodes.
    bool continueStretches = false;
    /// @brief When given, the indicator, Back and Continue take the test ids `<prefix>steps`, `<prefix>back` and
    ///        `<prefix>continue`; an empty prefix gives `steps`, `back` and `continue`.
    std::optional<std::string> testIdPrefix;
};

/// @brief The parts of a `stepper`, for a screen that places them itself, such as in the bars of `pinned`.
struct StepperParts {
    /// @brief The `steps` indicator.
    Node indicator;
    /// @brief The `switch` on the step, one case per step.
    Node body;
    /// @brief The footer, an `actionBar`: Back, a spacer unless Continue stretches, the extra nodes and Continue. The
    ///        buttons are the theme's `actions.gap` apart. Placed inside a dialog's or drawer's content it would be
    ///        that overlay's footer, so a stepper in an overlay is placed with `stepper`'s own column.
    Node footer;
};

namespace detail {

/// @brief What Continue does on a step that cannot continue: its `onBlocked` commands, then the focus on its
///        `blocking` element when it names one.
/// @param step The step.
/// @return The commands.
[[nodiscard]] inline Commands stepBlockedCommands(StepperStep const& step) {
    if (step.blocking && !step.onBlocked.empty()) {
        return Commands{seq(step.onBlocked), focus(*step.blocking)};
    }
    if (step.blocking) {
        return Commands{focus(*step.blocking)};
    }
    return step.onBlocked;
}

/// @brief Continue's text: the last step's finish text, else the step's own, else the shared one.
/// @param options The step state, the steps and the footer.
/// @return The text, switching on the step.
[[nodiscard]] inline Handle<std::string> stepperContinueText(StepperOptions const& options) {
    using Label = Handle<std::string>;
    auto const last = static_cast<std::int64_t>(options.steps.size()) - 1;
    auto const hasOwnLabel = [](StepperStep const& step) { return step.continueLabel.has_value(); };
    if (!std::ranges::any_of(options.steps, hasOwnLabel)) {
        return cond(eq(options.step, last), Label{options.finishLabel}, Label{options.continueLabel});
    }
    auto const textOf = [&](std::int64_t position) {
        auto const& own = options.steps.at(static_cast<std::size_t>(position)).continueLabel;
        if (own) {
            return *own;
        }
        return position == last ? options.finishLabel : options.continueLabel;
    };
    Label text{textOf(last)};
    for (auto position = last - 1; position >= 0; --position) {
        text = cond(eq(options.step, position), Label{textOf(position)}, text);
    }
    return text;
}

}  // namespace detail

/// @brief The parts of a wizard over screen state: a `steps` indicator built from the steps' labels and `step`, a
///        `switch` on `step` with one case per step, and a footer row of Back, a spacer, `extra` and Continue. Back
///        moves one step back and is disabled on the first; Continue moves one step on, or runs `onFinish` on the
///        last, while the step's `canContinue` holds, and otherwise runs its `onBlocked` and focuses its `blocking`
///        element. On a step that cannot continue and has no `blocking` element, Continue is disabled. Every part is
///        a node of ui/1; the helper writes the JSON a screen would write by hand.
/// @param options The step state, the steps and the footer.
/// @return The three parts.
[[nodiscard]] inline StepperParts stepperParts(StepperOptions const& options) {
    using Label = Handle<std::string>;
    std::vector<AnyHandle> items;
    std::vector<Case> cases;
    std::vector<Commands> onSteps;
    // Continue is disabled on a step that cannot continue and has no field to show the user: a click would do nothing.
    std::optional<Handle<bool>> enabled;
    auto const last = static_cast<std::int64_t>(options.steps.size()) - 1;
    std::int64_t index = 0;
    for (StepperStep const& step : options.steps) {
        Label const state = cond(options.step > index, Label{"done"},
                                 cond(eq(options.step, index), Label{"active"}, Label{"pending"}));
        items.push_back(obj({{"label", step.label}, {"state", state}}));
        cases.emplace_back(AnyHandle{index}, step.children);
        Commands const moveOn = index == last ? options.onFinish : Commands{set(options.step, options.step + 1)};
        Commands const blocked = detail::stepBlockedCommands(step);
        Commands const onStep =
            step.canContinue.present() ? Commands{ifThen(step.canContinue, moveOn, blocked)} : moveOn;
        onSteps.push_back(onStep);
        if (step.canContinue.present() && !step.blocking) {
            Handle<bool> const here = ne(options.step, index) || Handle<bool>{step.canContinue};
            enabled = enabled ? *enabled && here : here;
        }
        ++index;
    }
    auto const withId = [&options](Node const& node, std::string const& name) {
        return options.testIdPrefix ? node.testId(*options.testIdPrefix + name) : node;
    };
    // An else-chain, not one `if` per step: a step's own `set` would otherwise satisfy the next step's test, and one
    // click would move two steps.
    Commands continueCommands;
    for (auto position = static_cast<std::int64_t>(onSteps.size()) - 1; position >= 0; --position) {
        continueCommands = Commands{
            ifThen(eq(options.step, position), onSteps.at(static_cast<std::size_t>(position)), continueCommands)};
    }
    std::vector<Node> footer{withId(
        button({.label = options.backLabel, .onClick = set(options.step, options.step - 1)}).enabled(options.step > 0),
        "back")};
    if (!options.continueStretches) {
        footer.push_back(spacer().sizing(stretch()));
    }
    Json const extra = options.extra.json();
    for (Json const& node : std::get<Json::array_t>(extra.data)) {
        footer.emplace_back(node, options.extra.facts());
    }
    Node next = button({.label = detail::stepperContinueText(options),
                        .emphasis = ButtonEmphasis::Primary,
                        .onClick = continueCommands});
    if (options.continueStretches) {
        next = next.sizing(stretch(), content());
    }
    footer.push_back(withId(enabled ? next.enabled(*enabled) : next, "continue"));
    return {.indicator = withId(steps(list(items), options.step, options.labelled), "steps"),
            .body = switchOn(options.step, cases),
            .footer = actionBar(Nodes{footer})};
}

/// @brief A wizard over screen state: a `column` of the parts of `stepperParts`, the indicator, the step's body and
///        the footer.
/// @param options The step state, the steps and the footer.
/// @return The column.
[[nodiscard]] inline Node stepper(StepperOptions const& options) {
    StepperParts const parts = stepperParts(options);
    return column({parts.indicator, parts.body, parts.footer}, {.gap = 2});
}

/// @brief An expression read once per point of a chart's series, from the point's element (`{"row": ""}`).
using PointExpression = std::function<AnyHandle(AnyHandle const& point)>;

/// @brief How a `chart` series is drawn.
enum class SeriesStyle : std::uint8_t {
    Line,       ///< Points, joined by a line unless `joined` is false.
    Bars,       ///< A bar from the baseline to each value, beside the other `Bars` series at each position, or on them
                ///< in a `stacked` chart.
    Scatter,    ///< Points placed by `x`, never joined.
    Histogram,  ///< One bar per bin, from its `x` to its `xTo`; at most one per chart.
    Box,        ///< One box per point, from `low`, `q1`, `y` (the median), `q3` and `high`; at most one per chart.
};

/// @brief One series of a `chart`.
struct ChartSeries {
    /// @brief The series' name in the legend; required when the chart has two or more series.
    AnyHandle label;
    /// @brief The elements, one point each.
    AnyHandle points;
    /// @brief The value, a number or a quantity; `null` leaves a gap.
    PointExpression y;
    /// @brief The position along the axis, a number, a date or an instant; absent on every series spaces points by
    ///        index.
    PointExpression x;
    /// @brief The point's label on the horizontal axis.
    PointExpression xLabel;
    /// @brief Marks the point in a tone; `null` leaves it ordinary.
    PointExpression tone;
    /// @brief Text drawn beside the point.
    PointExpression note;
    /// @brief A `Histogram` bin's upper edge; its lower edge is `x`.
    PointExpression xTo;
    /// @brief A `Box` point's lower whisker end.
    PointExpression low;
    /// @brief A `Box` point's first quartile.
    PointExpression q1;
    /// @brief A `Box` point's third quartile.
    PointExpression q3;
    /// @brief A `Box` point's upper whisker end.
    PointExpression high;
    /// @brief Whether a line joins the points; only a `Line` series is ever joined, whatever this says.
    bool joined = true;
    /// @brief Whether the series is drawn as a line of points or as bars.
    SeriesStyle style = SeriesStyle::Line;
    /// @brief An application series type, `<application>.<type>`, registered with `registerChartType`; when not
    ///        empty it is the series' `style` in place of `style`, and the series gives the keys a `Line` series
    ///        gives.
    std::string type;
};

/// @brief How a chart's reference line is stroked.
enum class LineStyle : std::uint8_t {
    Solid,   ///< An unbroken line.
    Dashed,  ///< Dashes.
    Dotted,  ///< Dots.
};

/// @brief A horizontal reference line of a `chart`.
struct ReferenceLine {
    /// @brief Where the line is drawn, a number or a quantity.
    AnyHandle value;
    /// @brief Its label; absent, its value at the chart's places.
    AnyHandle label;
    /// @brief Its colour, a tone name; absent, `neutral`.
    AnyHandle tone;
    /// @brief Its stroke.
    LineStyle style = LineStyle::Solid;
};

/// @brief How a chart's axis places its values; pairs with the interpreter's `ChartScale`.
enum class AxisScale : std::uint8_t {
    Linear,  ///< At the value itself.
    Log,     ///< At the value's decimal logarithm; the axis holds values above 0 only.
};

/// @brief A tick a `chart` gives one of its axes.
struct AxisTick {
    /// @brief Where it is: a number or a quantity on the value axis, a number, a date or an instant on the horizontal.
    AnyHandle value;
    /// @brief Its text, at most 32 characters; absent, its value.
    AnyHandle label;
};

/// @brief A band of a `chart`: the value axis shaded from `from` to `to`.
struct ChartBandOptions {
    /// @brief Where it starts, below `to`.
    AnyHandle from;
    /// @brief Where it ends.
    AnyHandle to;
    /// @brief Its label, drawn inside it.
    AnyHandle label;
    /// @brief Its colour, a tone name; absent, `neutral`.
    AnyHandle tone;
};

/// @brief Options of `chart`.
struct ChartOptions {
    /// @brief The text alternative: what a reader must know from the chart.
    AnyHandle summary;
    /// @brief The series, one to four, in drawing order.
    std::vector<ChartSeries> series;
    /// @brief The reference lines, at most sixteen.
    std::vector<ReferenceLine> lines;
    /// @brief A fixed lower end of the value axis.
    AnyHandle yMin;
    /// @brief A fixed upper end of the value axis.
    AnyHandle yMax;
    /// @brief The places the axis's labels are shown at, 0 to 18; absent, the widest places of the values.
    std::optional<int> yPlaces;
    /// @brief The value axis's unit or name.
    AnyHandle yLabel;
    /// @brief The horizontal axis's scale; `Log` needs `x` on every series.
    AxisScale xScale = AxisScale::Linear;
    /// @brief The value axis's scale; `Log` takes no `Bars` series.
    AxisScale yScale = AxisScale::Linear;
    /// @brief The horizontal axis's ticks, at most 24, in place of the points' labels.
    std::vector<AxisTick> xTicks;
    /// @brief The value axis's ticks, at most 24, in place of the computed ones.
    std::vector<AxisTick> yTicks;
    /// @brief The bands, at most eight.
    std::vector<ChartBandOptions> bands;
    /// @brief The vertical reference lines, at most sixteen; a line's absent label draws none.
    std::vector<ReferenceLine> xLines;
    /// @brief Whether the `Bars` series, two or more, stand on one another at each position.
    bool stacked = false;
};

/// @brief A `chart` node: points, bars, histograms and box plots against linear or logarithmic axes, with reference
///        lines, bands and given ticks.
/// @param options The summary, the series, the lines and the axis.
/// @return The node.
[[nodiscard]] inline Node chart(ChartOptions const& options) {
    static constexpr std::array<char const*, 3> kStyles = {"solid", "dashed", "dotted"};
    static constexpr std::array<char const*, 5> kSeriesStyles = {"line", "bars", "scatter", "histogram", "box"};
    AnyHandle const point = row();
    auto const each = [&point](Json& part, char const* key, PointExpression const& read) {
        if (read) {
            AnyHandle const value = read(point);
            if (value.present()) {
                detail::put(part, key, value.json());
            }
        }
    };
    Json::array_t series;
    for (ChartSeries const& one : options.series) {
        Json part = Json::object_t{};
        if (one.label.present()) {
            detail::put(part, "label", one.label.json());
        }
        detail::put(part, "points", one.points.json());
        each(part, "y", one.y);
        each(part, "x", one.x);
        each(part, "xLabel", one.xLabel);
        each(part, "tone", one.tone);
        each(part, "note", one.note);
        each(part, "xTo", one.xTo);
        each(part, "low", one.low);
        each(part, "q1", one.q1);
        each(part, "q3", one.q3);
        each(part, "high", one.high);
        if (!one.joined) {
            detail::put(part, "joined", false);
        }
        if (!one.type.empty()) {
            detail::put(part, "style", one.type);
        } else if (one.style != SeriesStyle::Line) {
            detail::put(part, "style", std::string{kSeriesStyles.at(static_cast<std::size_t>(one.style))});
        }
        series.push_back(std::move(part));
    }
    detail::NodeWriter node{"chart"};
    node.put("summary", options.summary).raw("series", std::move(series));
    auto const linesOf = [](std::vector<ReferenceLine> const& from) {
        Json::array_t lines;
        for (ReferenceLine const& line : from) {
            Json part = Json::object_t{};
            detail::put(part, "value", line.value.json());
            if (line.label.present()) {
                detail::put(part, "label", line.label.json());
            }
            if (line.tone.present()) {
                detail::put(part, "tone", line.tone.json());
            }
            if (line.style != LineStyle::Solid) {
                detail::put(part, "style", std::string{kStyles.at(static_cast<std::size_t>(line.style))});
            }
            lines.push_back(std::move(part));
        }
        return lines;
    };
    auto const ticksOf = [](std::vector<AxisTick> const& from) {
        Json::array_t ticks;
        for (AxisTick const& tick : from) {
            Json part = Json::object_t{};
            detail::put(part, "value", tick.value.json());
            if (tick.label.present()) {
                detail::put(part, "label", tick.label.json());
            }
            ticks.push_back(std::move(part));
        }
        return ticks;
    };
    if (!options.lines.empty()) {
        node.raw("lines", linesOf(options.lines));
    }
    if (options.yPlaces) {
        node.raw("yPlaces", static_cast<std::int64_t>(*options.yPlaces));
    }
    node.put("yMin", options.yMin).put("yMax", options.yMax).put("yLabel", options.yLabel);
    // Each key is written only when it differs from what its absence means, so a chart without them is written as
    // it reads.
    if (options.xScale == AxisScale::Log) {
        node.text("xScale", "log");
    }
    if (options.yScale == AxisScale::Log) {
        node.text("yScale", "log");
    }
    if (!options.xTicks.empty()) {
        node.raw("xTicks", ticksOf(options.xTicks));
    }
    if (!options.yTicks.empty()) {
        node.raw("yTicks", ticksOf(options.yTicks));
    }
    if (!options.bands.empty()) {
        Json::array_t bands;
        for (ChartBandOptions const& band : options.bands) {
            Json part = Json::object_t{};
            detail::put(part, "from", band.from.json());
            detail::put(part, "to", band.to.json());
            if (band.label.present()) {
                detail::put(part, "label", band.label.json());
            }
            if (band.tone.present()) {
                detail::put(part, "tone", band.tone.json());
            }
            bands.push_back(std::move(part));
        }
        node.raw("bands", std::move(bands));
    }
    if (!options.xLines.empty()) {
        node.raw("xLines", linesOf(options.xLines));
    }
    if (options.stacked) {
        node.raw("stacked", true);
    }
    return node.done();
}

/// @brief A `keyValue` node.
/// @param items The pairs, `[{label, value}]`.
/// @return The node.
[[nodiscard]] inline Node keyValue(AnyHandle const& items) {
    return detail::NodeWriter{"keyValue"}.put("items", items).done();
}

/// @brief Options of `keyValue`.
struct KeyValueOptions {
    /// @brief The pairs: a list of `{label, value, spans, tone}` records.
    AnyHandle items;
    /// @brief Where each caption sits: `Inline`, beside its value, or `Stacked`, above it; absent writes no key, which
    ///        is inline.
    std::optional<::morph::forms::FieldLayout> fieldLayout;
    /// @brief The width of the caption column in units, 1 to 64; absent sizes it to the widest caption. It needs
    ///        inline captions.
    std::optional<int> captionWidth;
};

/// @brief A `keyValue` node with its options.
/// @param options The pairs and where their captions sit.
/// @return The node.
[[nodiscard]] inline Node keyValue(KeyValueOptions const& options) {
    detail::NodeWriter node{"keyValue"};
    node.put("items", options.items);
    if (options.fieldLayout) {
        node.text("fieldLayout", *options.fieldLayout == ::morph::forms::FieldLayout::Stacked ? "stacked" : "inline");
    }
    if (options.captionWidth) {
        node.raw("captionWidth", AnyHandle{std::int64_t{*options.captionWidth}}.json());
    }
    return node.done();
}

/// @brief Options of `emptyState`.
struct EmptyStateOptions {
    /// @brief The title.
    AnyHandle title;
    /// @brief The text.
    AnyHandle text;
    /// @brief An icon.
    AnyHandle icon;
    /// @brief Its action.
    std::optional<ActionPart> action;
};

/// @brief An `emptyState` node.
/// @param options The empty state.
/// @return The node.
[[nodiscard]] inline Node emptyState(EmptyStateOptions const& options) {
    detail::NodeWriter node{"emptyState"};
    node.put("title", options.title).put("text", options.text).put("icon", options.icon);
    detail::actionPart(node, options.action);
    return node.done();
}

/// @brief A `splitter` node.
/// @param children    The panes.
/// @param orientation The orientation.
/// @param sizes       The initial sizes.
/// @return The node.
[[nodiscard]] inline Node splitter(Nodes const& children, AnyHandle const& orientation = {},
                                   AnyHandle const& sizes = {}) {
    return detail::NodeWriter{"splitter"}
        .put("orientation", orientation)
        .put("sizes", sizes)
        .put("children", children)
        .done();
}

/// @brief Options of `collapsible`.
struct CollapsibleOptions {
    /// @brief The title.
    AnyHandle title;
    /// @brief Whether it is open.
    AnyHandle open;
    /// @brief Nodes shown beside the title.
    Nodes header;
    /// @brief Commands run on a toggle.
    Commands onToggle;
};

/// @brief A `collapsible` node.
/// @param children The content.
/// @param options  The title, header and toggle.
/// @return The node.
[[nodiscard]] inline Node collapsible(Nodes const& children, CollapsibleOptions const& options = {}) {
    return detail::NodeWriter{"collapsible"}
        .put("title", options.title)
        .put("open", options.open)
        .put("header", options.header)
        .put("children", children)
        .put("onToggle", options.onToggle)
        .done();
}

/// @brief Options of `dropZone`.
struct DropZoneOptions {
    /// @brief The accepted types.
    AnyHandle accept;
    /// @brief Whether several files may be dropped.
    AnyHandle multiple;
    /// @brief Commands run with the dropped files as `event`.
    Commands onDrop;
};

/// @brief A `dropZone` node.
/// @param children The content.
/// @param options  The accepted files and the drop.
/// @return The node.
[[nodiscard]] inline Node dropZone(Nodes const& children, DropZoneOptions const& options = {}) {
    return detail::NodeWriter{"dropZone"}
        .put("accept", options.accept)
        .put("multiple", options.multiple)
        .put("children", children)
        .put("onDrop", options.onDrop)
        .done();
}

/// @brief A `customize` node: the editor of a customization point.
/// @param point The point.
/// @return The node.
[[nodiscard]] inline Node customize(Point const& point) {
    return detail::NodeWriter{"customize"}.text("point", point.name()).done();
}

/// @brief A `boundary` node: `loading` until its queries have values, `error` when one failed without one.
/// @param children The content.
/// @param loading  The nodes shown while loading.
/// @param error    The nodes shown on a failure; `ref("boundary.error")` and `retry()` are valid in them.
/// @return The node.
[[nodiscard]] inline Node boundary(Nodes const& children, Nodes const& loading = {}, Nodes const& error = {}) {
    return detail::NodeWriter{"boundary"}.put("loading", loading).put("error", error).put("children", children).done();
}

/// @brief An overlay on one field of a form (spec 6 §10), applied to the parsed form model.
struct FieldSettings {
    /// @brief Leaves the field out.
    AnyHandle omit;
    /// @brief Hides the field.
    AnyHandle hidden;
    /// @brief The label.
    AnyHandle label;
    /// @brief The display unit.
    AnyHandle unit;
    /// @brief The places the field is entered with; it may follow an expression, and overrides the schema's
    ///        `x-decimalPlaces` for the field.
    AnyHandle decimals;
    /// @brief The widget.
    AnyHandle widget;
    /// @brief What an empty input is sent as.
    AnyHandle blankAs;
};

/// @brief One field of a form's `fields` overlay, by member pointer.
/// @tparam Action The form's action.
template <typename Action>
class FieldOverlay {
public:
    /// @brief An overlay.
    /// @tparam Member The member's type.
    /// @param member   The member.
    /// @param settings The overlay.
    template <typename Member>
    FieldOverlay(Member Action::* member, FieldSettings settings)
        : _name{detail::memberName(member)}, _settings{std::move(settings)} {}

    /// @brief The overlay's JSON.
    /// @return The field name and its settings.
    [[nodiscard]] std::pair<std::string, Json> json() const {
        Json settings = Json::object_t{};
        auto put = [&settings](char const* key, AnyHandle const& value) {
            if (value.present()) {
                detail::put(settings, key, value.json());
            }
        };
        put("omit", _settings.omit);
        put("hidden", _settings.hidden);
        put("label", _settings.label);
        put("unit", _settings.unit);
        put("decimals", _settings.decimals);
        put("widget", _settings.widget);
        put("blankAs", _settings.blankAs);
        return {_name, std::move(settings)};
    }

private:
    std::string _name;
    FieldSettings _settings;
};

/// @brief How a `form`, `collection` or `wizard` presents its forms: the keys every one of them takes.
struct FormPresentation {
    /// @brief A heading over the fields; on a collection or a wizard, the view's heading in place of the schema's.
    ///        Absent shows none on a form.
    AnyHandle title;
    /// @brief The explicit-mode button's label, which the status line names; absent is `Submit`.
    AnyHandle submitLabel;
    /// @brief Whether the status line and a successful reply show; absent shows them. A failure always shows.
    std::optional<bool> showStatus;
    /// @brief The columns of every group's grid, 1 to 12; absent keeps the engine's.
    std::optional<int> columns;
    /// @brief Where every cell puts its caption; absent stacks it over the control.
    std::optional<::morph::forms::FieldLayout> fieldLayout;
    /// @brief The width of every inline caption column in units, 1 to 64; absent keeps the engine's. It needs
    ///        `fieldLayout` `Inline`.
    std::optional<int> captionWidth;
};

namespace detail {

/// @brief Writes @p presentation's keys on @p node.
/// @param node         The node being written.
/// @param presentation The keys.
inline void present(NodeWriter& node, FormPresentation const& presentation) {
    node.put("title", presentation.title).put("submitLabel", presentation.submitLabel);
    if (presentation.showStatus) {
        node.raw("showStatus", AnyHandle{*presentation.showStatus}.json());
    }
    if (presentation.columns) {
        node.raw("columns", AnyHandle{std::int64_t{*presentation.columns}}.json());
    }
    if (presentation.fieldLayout) {
        node.text("fieldLayout",
                  *presentation.fieldLayout == ::morph::forms::FieldLayout::Inline ? "inline" : "stacked");
    }
    if (presentation.captionWidth) {
        node.raw("captionWidth", AnyHandle{std::int64_t{*presentation.captionWidth}}.json());
    }
}

}  // namespace detail

/// @brief Options of `form`.
/// @tparam Action The form's action.
template <typename Action>
struct FormOptions {
    /// @brief The values the form starts from.
    AnyHandle prefill;
    /// @brief The identity of the record `prefill` holds: a new value of the same key keeps the fields the user
    ///        changed, a new key loads every field. Without one, only the first value keeps them.
    AnyHandle key;
    /// @brief How it submits, such as `explicit`.
    std::string submit;
    /// @brief When its errors show. A client does not follow it yet: it reports the key and shows a field's error as
    ///        soon as its draft does not encode.
    std::optional<ShowErrors> showErrors;
    /// @brief The `fields` overlay.
    std::vector<FieldOverlay<Action>> fields;
    /// @brief Commands run on submit.
    Commands onSubmit;
    /// @brief Commands run after a successful submit.
    Commands onSuccess;
    /// @brief Commands run after a failed submit.
    Commands onError;
    /// @brief The title, button label, status line and columns.
    FormPresentation presentation{};
};

/// @brief A `form` node: a schema form of the forms engine over an action (spec 2); each field takes its label
///        from the schema or the overlay.
/// @tparam Action The action.
/// @tparam Model  The model type of the alias; it must run the action.
/// @param model   The alias.
/// @param options The prefill, overlay and command lists.
/// @return The node.
template <typename Action, typename Model>
    requires Runs<Model, Action>
[[nodiscard]] Node form(ModelHandle<Model> const& model, FormOptions<Action> const& options = {}) {
    CatalogFacts facts;
    facts.action<Model, Action>();
    detail::NodeWriter node{"form"};
    node.text("model", model.alias())
        .text("action", std::string{::morph::model::ActionTraits<Action>::typeId()})
        .put("prefill", options.prefill)
        .put("key", options.key)
        .text("submit", options.submit);
    if (options.showErrors) {
        node.text("showErrors", showErrorsName(*options.showErrors));
    }
    if (!options.fields.empty()) {
        Json overlay = Json::object_t{};
        for (FieldOverlay<Action> const& field : options.fields) {
            auto [name, settings] = field.json();
            detail::put(overlay, name, std::move(settings));
        }
        node.raw("fields", std::move(overlay));
    }
    detail::present(node, options.presentation);
    return node.put("onSubmit", options.onSubmit)
        .put("onSuccess", options.onSuccess)
        .put("onError", options.onError)
        .facts(facts)
        .done();
}

/// @brief A `collection` node: the forms engine's list screen over an action.
/// @tparam Action The action.
/// @tparam Model  The model type of the alias; it must run the action.
/// @param model        The alias.
/// @param presentation The keys that reach every form the view draws; its title replaces the view's heading.
/// @return The node.
template <typename Action, typename Model>
    requires Runs<Model, Action>
[[nodiscard]] Node collection(ModelHandle<Model> const& model, FormPresentation const& presentation = {}) {
    CatalogFacts facts;
    facts.action<Model, Action>();
    detail::NodeWriter node{"collection"};
    node.text("model", model.alias()).text("action", std::string{::morph::model::ActionTraits<Action>::typeId()});
    detail::present(node, presentation);
    return node.facts(facts).done();
}

/// @brief A `wizard` node: the forms engine's wizard over an action.
/// @tparam Action The action.
/// @tparam Model  The model type of the alias; it must run the action.
/// @param model        The alias.
/// @param presentation The keys that reach every step's form; its title replaces the view's heading.
/// @return The node.
template <typename Action, typename Model>
    requires Runs<Model, Action>
[[nodiscard]] Node wizard(ModelHandle<Model> const& model, FormPresentation const& presentation = {}) {
    CatalogFacts facts;
    facts.action<Model, Action>();
    detail::NodeWriter node{"wizard"};
    node.text("model", model.alias()).text("action", std::string{::morph::model::ActionTraits<Action>::typeId()});
    detail::present(node, presentation);
    return node.facts(facts).done();
}

/// @brief Options of `custom`.
struct CustomOptions {
    /// @brief The props, by name.
    std::vector<std::pair<std::string, AnyHandle>> props;
    /// @brief The component's events and the commands they run.
    std::vector<std::pair<std::string, Commands>> on;
};

/// @brief A `custom` node: a declared component with its props and events.
/// @param component The component.
/// @param options   The props and events.
/// @return The node.
[[nodiscard]] inline Node custom(ComponentRef const& component, CustomOptions const& options = {}) {
    detail::NodeWriter node{"custom"};
    node.text("name", component.name());
    if (!options.props.empty()) {
        Json props = Json::object_t{};
        for (auto const& [name, value] : options.props) {
            detail::put(props, name, value.json());
        }
        node.raw("props", std::move(props));
    }
    if (!options.on.empty()) {
        Json events = Json::object_t{};
        for (auto const& [name, commands] : options.on) {
            detail::put(events, name, commands.json());
        }
        node.raw("on", std::move(events));
    }
    return node.done();
}

/// @brief A `place` node: shows a part here, with a scope of its own.
/// @param part The part.
/// @param args What it is given, by param, each read here and followed.
/// @return The node.
[[nodiscard]] inline Node place(PartRef const& part, std::vector<std::pair<std::string, AnyHandle>> const& args = {}) {
    detail::NodeWriter node{"place"};
    node.text("part", part.name());
    if (!args.empty()) {
        Json given = Json::object_t{};
        for (auto const& [name, value] : args) {
            detail::put(given, name, value.json());
        }
        node.raw("args", std::move(given));
    }
    return node.done();
}

/// @brief A `place` node of a part that moves.
/// @param part The part.
/// @param when Whether the part may be here; the first place in the document whose condition holds shows it.
/// @return The node.
[[nodiscard]] inline Node placeWhen(PartRef const& part, AnyHandle const& when) {
    detail::NodeWriter node{"place"};
    node.text("part", part.name());
    node.put("when", when);
    return node.done();
}

// ── Accessibility ────────────────────────────────────────────────────────────────────────────────────────────────

namespace detail {

/// @brief Whether a node has a property that names it: present, and not the constant `""` or `null`.
/// @param node The node.
/// @param key  The property.
/// @return Whether it names the node.
[[nodiscard]] inline bool names(DocNode const& node, std::string_view key) {
    ExprPtr const value = node.prop(key);
    if (value == nullptr) {
        return false;
    }
    if (value->kind != ExprKind::Literal) {
        return true;
    }
    std::string const* const text = value->literal.asString();
    return !value->literal.isNull() && (text == nullptr || !text->empty());
}

/// @brief Whether a node has an `a11y.name` that names it.
/// @param node The node.
/// @return Whether it has.
[[nodiscard]] inline bool hasA11yName(DocNode const& node) {
    auto const parts = node.partList("a11y");
    return !parts.empty() && names(*parts.front(), "name");
}

/// @brief The accessibility rule a node breaks, if any.
/// @param node The node.
/// @return The rule, or empty.
[[nodiscard]] inline std::string brokenRule(DocNode const& node) {
    static constexpr std::array<std::string_view, 7> kInputs = {
        "textInput", "dateTimeInput", "slider", "select", "checkbox", "filePicker", "colorInput",
    };
    std::string_view const kind = node.kind;
    if (std::ranges::find(kInputs, kind) != kInputs.end()) {
        if (names(node, "label") || hasA11yName(node)) {
            return {};
        }
        return "accessibility: a `" + node.kind + "` has a `label` or an `a11y.name`";
    }
    if (kind == "button") {
        if (names(node, "label") || hasA11yName(node)) {
            return {};
        }
        return "accessibility: a button without text has an `a11y.name`; an icon alone does not name it";
    }
    if (kind == "dialog" || kind == "drawer") {
        if (names(node, "title") || hasA11yName(node)) {
            return {};
        }
        return "accessibility: a `" + node.kind + "` has a `title` or an `a11y.name`";
    }
    if (kind == "group") {
        if (names(node, "label") || hasA11yName(node)) {
            return {};
        }
        return "accessibility: a `group` has a `label` or an `a11y.name`";
    }
    if ((kind == "table" || kind == "custom" || kind == "page") && !hasA11yName(node)) {
        return "accessibility: a `" + node.kind + "` has an `a11y.name`";
    }
    return {};
}

// NOLINTBEGIN(misc-no-recursion): the view is walked node by node; its depth is bounded by kMaxJsonDepth.

/// @brief The first accessibility rule a node or a node under it breaks.
/// @param node     The node.
/// @param document The document's id.
/// @return The refusal, or nothing.
[[nodiscard]] inline std::optional<Refusal> accessibilityOf(DocNode const& node, std::string const& document);

/// @brief The first accessibility rule the nodes of a list break.
/// @param nodes    The nodes.
/// @param document The document's id.
/// @return The refusal, or nothing.
[[nodiscard]] inline std::optional<Refusal> accessibilityOf(std::span<DocNodePtr const> nodes,
                                                            std::string const& document) {
    for (DocNodePtr const& child : nodes) {
        if (auto refusal = accessibilityOf(*child, document)) {
            return refusal;
        }
    }
    return std::nullopt;
}

inline std::optional<Refusal> accessibilityOf(DocNode const& node, std::string const& document) {
    if (std::string rule = brokenRule(node); !rule.empty()) {
        return Refusal{.document = document, .path = node.path, .reason = std::move(rule)};
    }
    for (auto const& [key, nodes] : node.children) {
        if (auto refusal = accessibilityOf(std::span<DocNodePtr const>{nodes}, document)) {
            return refusal;
        }
    }
    for (auto const& [key, parts] : node.parts) {
        for (DocNodePtr const& part : parts) {
            for (auto const& [childKey, nodes] : part->children) {
                if (auto refusal = accessibilityOf(std::span<DocNodePtr const>{nodes}, document)) {
                    return refusal;
                }
            }
        }
    }
    return std::nullopt;
}

// NOLINTEND(misc-no-recursion)

}  // namespace detail

/// @brief The accessibility rules of spec 5 §11, which registration runs after the load-time validation.
///
/// Every text input, date-time input, slider, select, checkbox, file picker and colour input has a `label` or an
/// `a11y.name`; a button without a `label`, every `custom` node and every `table` has an `a11y.name`; every `dialog`
/// and `drawer` has a `title` or an `a11y.name`, and every `group` a `label` or an `a11y.name`. An `icon` never
/// counts, and neither does a label or name written as the constant `""` or `null`. A form field takes its field's
/// label, so a `form` is not checked. The view, every part's and every component's fallback are walked; the client
/// does not run these rules.
/// @param document The loaded document.
/// @return The first rule broken, with the node's path, or nothing.
[[nodiscard]] inline std::optional<Refusal> checkAccessibility(Document const& document) {
    if (document.view) {
        if (auto refusal = detail::accessibilityOf(*document.view, document.id)) {
            return refusal;
        }
    }
    for (auto const& [name, part] : document.parts) {
        if (auto refusal = detail::accessibilityOf(*part.view, document.id)) {
            return refusal;
        }
    }
    for (auto const& [name, component] : document.components) {
        if (component.fallback) {
            if (auto refusal = detail::accessibilityOf(*component.fallback, document.id)) {
                return refusal;
            }
        }
    }
    return std::nullopt;
}

// ── Guided tours ─────────────────────────────────────────────────────────────────────────────────────────────────

/// @brief One step of a guided tour (`docs/spec/ui/tours.md`).
struct TourStep {
    /// @brief The step's title.
    Handle<std::string> title;
    /// @brief Its body; absent for none.
    Handle<std::string> body;
    /// @brief The screen it opens first; empty for none.
    std::string screen;
    /// @brief The params it opens that screen with: literal values.
    ValueRecord params;
    /// @brief The test id it rings; empty for a card with nothing ringed.
    std::string target;
    /// @brief The screen whose opening moves the tour on; empty for a step that waits for Next.
    std::string advanceOn;
};

/// @brief A guided tour: data the server builds once, with no lifecycle.
struct Tour {
    /// @brief Its id: `[a-z0-9-]+`, at most 64 characters.
    std::string id;
    /// @brief The screen it belongs to; empty for a general tour.
    std::string screen;
    /// @brief Its title.
    Handle<std::string> title;
    /// @brief Its summary; absent for none.
    Handle<std::string> summary;
    /// @brief Its steps.
    std::vector<TourStep> steps;
};

/// @brief One tour as the app document's `tours` holds it.
/// @param tour The tour.
/// @return Its JSON.
/// @throws AuthoringError naming the tour, and the step when it is one, whose title is absent.
[[nodiscard]] inline Json tourJson(Tour const& tour) {
    if (!tour.title.present()) {
        throw AuthoringError{"the tour `" + tour.id + "` has no title"};
    }
    Json json = Json::object_t{};
    detail::put(json, "id", tour.id);
    if (!tour.screen.empty()) {
        detail::put(json, "screen", tour.screen);
    }
    detail::put(json, "title", tour.title.json());
    if (tour.summary.present()) {
        detail::put(json, "summary", tour.summary.json());
    }
    Json steps = Json::array_t{};
    for (std::size_t index = 0; index < tour.steps.size(); ++index) {
        TourStep const& step = tour.steps.at(index);
        if (!step.title.present()) {
            throw AuthoringError{"step " + std::to_string(index + 1) + " of the tour `" + tour.id + "` has no title"};
        }
        Json out = Json::object_t{};
        detail::put(out, "title", step.title.json());
        if (step.body.present()) {
            detail::put(out, "body", step.body.json());
        }
        if (!step.screen.empty()) {
            detail::put(out, "screen", step.screen);
        }
        if (!step.params.empty()) {
            Json params = Json::object_t{};
            for (auto const& [name, value] : step.params) {
                detail::put(params, name, valueToJson(value));
            }
            detail::put(out, "params", std::move(params));
        }
        if (!step.target.empty()) {
            detail::put(out, "target", step.target);
        }
        if (!step.advanceOn.empty()) {
            Json advance = Json::object_t{};
            detail::put(advance, "screen", step.advanceOn);
            detail::put(out, "advanceOn", std::move(advance));
        }
        std::get<Json::array_t>(steps.data).push_back(std::move(out));
    }
    detail::put(json, "steps", std::move(steps));
    return json;
}

/// @brief The app document's text with @p tours as its `tours` member, for `UiRegistry::addFile`.
/// @param appDocument The app document's JSON text.
/// @param tours       The tours, in the order the Tours menu lists them.
/// @return The text, or why it cannot be written: the document is not a JSON object, it declares `tours` already, a
///         title is absent, or the result cannot be serialised.
[[nodiscard]] inline std::expected<std::string, Refusal> withTours(std::string_view appDocument,
                                                                   std::vector<Tour> const& tours) {
    auto document = parseJson(appDocument);
    auto* const object = document ? std::get_if<Json::object_t>(&document->data) : nullptr;
    if (object == nullptr) {
        return std::unexpected(Refusal{.document = "app", .path = {}, .reason = "the app document is a JSON object"});
    }
    if (object->contains("tours")) {
        return std::unexpected(
            Refusal{.document = "app", .path = "/tours", .reason = "the app document declares its own `tours`"});
    }
    Json list = Json::array_t{};
    try {
        for (Tour const& tour : tours) {
            std::get<Json::array_t>(list.data).push_back(tourJson(tour));
        }
    } catch (AuthoringError const& error) {
        return std::unexpected(Refusal{.document = "app", .path = "/tours", .reason = error.what()});
    }
    object->insert_or_assign("tours", std::move(list));
    auto text = ::morph::json::write(*document);
    if (!text) {
        return std::unexpected(Refusal{.document = "app", .path = {}, .reason = "the app document cannot be written"});
    }
    return *std::move(text);
}

// ── Screens and registration ─────────────────────────────────────────────────────────────────────────────────────

/// @brief A screen's emitted document: its JSON, the text that is served, and the catalog facts of its types.
struct Emitted {
    /// @brief The document.
    Json json = Json::object_t{};
    /// @brief The document as compact JSON text.
    std::string text;
    /// @brief The catalog facts of the models and actions it names.
    CatalogFacts facts;
};

/// @brief A screen definition: an id and the builder that writes the document.
class Screen {
public:
    /// @brief Declares on the screen's scope and returns the view.
    using Builder = std::function<Node(Scope&)>;

    /// @brief A screen.
    /// @param screenId The document id.
    /// @param builder  The builder.
    Screen(std::string screenId, Builder builder) : _id{std::move(screenId)}, _builder{std::move(builder)} {}

    /// @brief The document id.
    /// @return The id.
    [[nodiscard]] std::string const& id() const noexcept { return _id; }

    /// @brief Runs the builder and writes the document.
    /// @return The document, or a refusal at the root naming what the builder could not write.
    [[nodiscard]] std::expected<Emitted, Refusal> write() const {
        try {
            Scope scope;
            Node const view = _builder(scope);
            Emitted out;
            out.json = scope.document(_id, view);
            out.facts = scope.facts();
            out.facts.merge(view.facts());
            if (!out.facts.clash.empty()) {
                return std::unexpected(Refusal{.document = _id, .path = "", .reason = out.facts.clash});
            }
            // Writing a JSON tree cannot fail; empty text would be refused by the loader as not JSON.
            out.text = ::morph::json::write(out.json).value_or(std::string{});
            return out;
        } catch (std::exception const& error) {
            return std::unexpected(Refusal{.document = _id, .path = "", .reason = error.what()});
        } catch (...) {
            return std::unexpected(Refusal{.document = _id,
                                           .path = "",
                                           .reason = "the screen's builder threw an exception that is not a "
                                                     "std::exception"});
        }
    }

private:
    std::string _id;
    Builder _builder;
};

/// @brief A screen with its id as a template argument, as spec 5 §11 writes it.
/// @tparam Id The document id.
/// @param builder The builder.
/// @return The screen.
template <morph::detail::FixedString Id>
[[nodiscard]] Screen screen(Screen::Builder builder) {
    return Screen{std::string{Id.view()}, std::move(builder)};
}

/// @brief A screen.
/// @param screenId The document id.
/// @param builder  The builder.
/// @return The screen.
[[nodiscard]] inline Screen screen(std::string screenId, Screen::Builder builder) {
    return Screen{std::move(screenId), std::move(builder)};
}

/// @brief A registered screen: the text that is served and the document it loads as.
struct RegisteredScreen {
    /// @brief The document id.
    std::string id;
    /// @brief The document as compact JSON text.
    std::string text;
    /// @brief The loaded document.
    Document document;
    /// @brief What its load asked of the registration's catalog: `UiRegistry::addScreen` takes it with `text` and
    ///        `document` and loads the screen again only when its own catalog answers differently.
    std::shared_ptr<LoadRecord const> record;
};

/// @brief The screens of an application, each validated once when it is registered.
///
/// Registration emits a screen's JSON once, loads it with `loadDocumentText` and the registry's catalog — the facts
/// of every model and action the registered screens name, the screen's own first — and then runs
/// `checkAccessibility`. A screen that fails is not registered. The load is recorded (`recordingCatalog`), so a
/// `UiRegistry` given the registered screen need not load it again.
class ScreenRegistry {
public:
    /// @brief Registers a screen.
    /// @param screen The screen.
    /// @return The registered screen, or the first refusal: the builder's, the load-time validation's, an
    ///         accessibility rule's, or a duplicate id.
    std::expected<RegisteredScreen const*, Refusal> add(Screen const& screen) {
        settle();
        return addSettled(screen);
    }

    /// @brief Registers a screen and keeps its refusal rather than returning it, for registration at static
    ///        initialisation, where nothing could report it; a server's test asserts `refusals()` is empty and
    ///        `lost()` is zero.
    ///
    /// Never throws, because its caller is a static initialiser, where an exception cannot be caught. A builder's
    /// own exceptions are already refusals; anything thrown while making the screen or keeping its refusal, such
    /// as an allocation failure, is counted by `lost()`.
    /// @tparam Make A callable that returns the `Screen`.
    /// @param make Makes the screen; it is called inside the registration, so its exceptions are caught too.
    template <std::invocable Make>
    void enroll(Make const& make) noexcept {
        settle();
        enrollSettled(make);
    }

    /// @brief Registers a screen and keeps its refusal rather than returning it.
    /// @param screen The screen.
    void enroll(Screen const& screen) noexcept {
        enroll([&screen] { return screen; });
    }

    /// @brief Keeps a screen's factory, which `enroll` runs at the first read of the registry rather than now: what
    ///        `MORPH_REGISTER_SCREEN` runs at static initialisation, where making a screen that names an action would
    ///        resolve the process's registries before every model and action has registered.
    ///
    /// Never throws; a factory that cannot be kept is counted by `lost()`.
    /// @tparam Make A callable that returns the `Screen`.
    /// @param make Makes the screen, at the first read.
    template <std::invocable Make>
    void defer(Make make) noexcept {
        try {
            _pending.emplace_back(std::move(make));
        } catch (...) {
            ++_lost;
        }
    }

    /// @brief How many enrolments failed without a refusal to keep, because something threw outside the builder.
    /// @return The count.
    [[nodiscard]] std::size_t lost() const noexcept {
        settle();
        return _lost;
    }

    /// @brief A registered screen by id.
    /// @param screenId The id.
    /// @return The screen, or `nullptr`.
    [[nodiscard]] RegisteredScreen const* find(std::string_view screenId) const {
        settle();
        return findSettled(screenId);
    }

    /// @brief How many screens are registered.
    /// @return The count.
    [[nodiscard]] std::size_t size() const noexcept {
        settle();
        return _screens.size();
    }

    /// @brief The refusals `enroll` kept.
    /// @return The refusals, in order.
    [[nodiscard]] std::vector<Refusal> const& refusals() const noexcept {
        settle();
        return _refusals;
    }

    /// @brief The catalog of every model and action the registered screens name, for a local-mode client.
    /// @return The catalog.
    [[nodiscard]] Catalog catalog() const {
        settle();
        return _facts.catalog();
    }

private:
    // What `add` does once the deferred screens are in: `settle` enrols each through it, so that one deferred earlier
    // is registered before one deferred later.
    std::expected<RegisteredScreen const*, Refusal> addSettled(Screen const& screen) {
        if (findSettled(screen.id()) != nullptr) {
            return std::unexpected(
                Refusal{.document = screen.id(), .path = "/id", .reason = "a screen with this id is registered"});
        }
        auto emitted = screen.write();
        if (!emitted) {
            return std::unexpected(std::move(emitted.error()));
        }
        CatalogFacts facts = emitted->facts;
        facts.merge(_facts);
        if (!facts.clash.empty()) {
            return std::unexpected(Refusal{.document = screen.id(), .path = "", .reason = facts.clash});
        }
        auto record = std::make_shared<LoadRecord>();
        record->text = emitted->text;
        auto loaded =
            loadDocumentText(emitted->text, LoadOptions{.catalog = recordingCatalog(facts.catalog(), record)});
        if (!loaded) {
            return std::unexpected(std::move(loaded.error()));
        }
        if (auto refusal = checkAccessibility(*loaded)) {
            return std::unexpected(std::move(*refusal));
        }
        for (LoadWarning const& warning : loaded->warnings) {
            morph::log::logWarn(warning.message(loaded->id));
        }
        _facts = std::move(facts);
        _screens.push_back(std::make_unique<RegisteredScreen>(RegisteredScreen{.id = screen.id(),
                                                                               .text = std::move(emitted->text),
                                                                               .document = std::move(*loaded),
                                                                               .record = std::move(record)}));
        return _screens.back().get();
    }

    // What `enroll` does once the deferred screens are in.
    template <typename Make>
    void enrollSettled(Make const& make) noexcept {
        try {
            Screen const screen = make();
            if (auto added = addSettled(screen); !added) {
                _refusals.push_back(std::move(added.error()));
            }
        } catch (...) {
            ++_lost;
        }
    }

    // Makes the screens `defer` kept, in the order they were kept. A read is what completes a deferred
    // registration, so the readers are const while the registry they read is filled here.
    void settle() const noexcept {
        while (!_pending.empty()) {
            std::function<Screen()> const make = std::move(_pending.front());
            _pending.erase(_pending.begin());
            // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast): the registry itself is never a const object.
            const_cast<ScreenRegistry*>(this)->enrollSettled(make);
        }
    }

    [[nodiscard]] RegisteredScreen const* findSettled(std::string_view screenId) const {
        for (auto const& registered : _screens) {
            if (registered->id == screenId) {
                return registered.get();
            }
        }
        return nullptr;
    }

    std::vector<std::unique_ptr<RegisteredScreen>> _screens;
    std::vector<Refusal> _refusals;
    std::size_t _lost = 0;
    CatalogFacts _facts;
    mutable std::vector<std::function<Screen()>> _pending;
};

/// @brief The process's screen registry, which `MORPH_REGISTER_SCREEN` enrols into.
/// @return The registry.
[[nodiscard]] MORPH_API ScreenRegistry& screenRegistry() noexcept;

/// @brief Enrols a screen into the process's registry; what `MORPH_REGISTER_SCREEN` runs. The screen is made at the
///        registry's first read, after static initialisation, so every model and action is registered by then.
/// @tparam Make A callable that returns the `Screen`.
/// @param make Makes the screen, inside the registration.
/// @return `true`, for the static initialiser that runs it.
template <std::invocable Make>
bool enrollScreen(Make const& make) noexcept {
    screenRegistry().defer(make);
    return true;
}

// NOLINTEND(bugprone-easily-swappable-parameters)

}  // namespace morph::ui::author

/// @brief Concatenates two tokens after expanding them.
// NOLINTBEGIN(cppcoreguidelines-macro-usage): registration at static initialisation is a macro, as for models.
#define MORPH_UI_AUTHOR_CAT_(a, b) a##b
/// @brief Concatenates two tokens after expanding them.
#define MORPH_UI_AUTHOR_CAT(a, b) MORPH_UI_AUTHOR_CAT_(a, b)

// The registrar is a namespace-scope `const bool` initialised before main. `enrollScreen` is noexcept and keeps
// any failure as a refusal, but clang-tidy does not see through the template call and attributes a possible throw
// to every expansion site, so the check is suppressed here, once.
// NOLINTBEGIN(bugprone-throwing-static-initialization,cert-err58-cpp)
/// @brief Enrols a screen into the process's registry at static initialisation. A refusal is kept in
///        `screenRegistry().refusals()`, which a server's test asserts is empty.
/// @param SCREEN The screen: an expression, such as a call of a function that returns it, or an object defined
///               before the macro in the same translation unit.
#define MORPH_REGISTER_SCREEN(SCREEN)                                                                     \
    namespace {                                                                                           \
    [[maybe_unused]] bool const MORPH_UI_AUTHOR_CAT(morphUiScreen_,                                       \
                                                    __COUNTER__) = ::morph::ui::author::enrollScreen([] { \
        return (SCREEN);                                                                                  \
    });                                                                                                   \
    }
// NOLINTEND(bugprone-throwing-static-initialization,cert-err58-cpp)
// NOLINTEND(cppcoreguidelines-macro-usage)
