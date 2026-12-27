// SPDX-License-Identifier: Apache-2.0

// The non-template definitions of <morph/forms/engine/form_session.hpp>.

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <morph/attributes.hpp>
#include <morph/core/callback_scope.hpp>
#include <morph/core/completion.hpp>
#include <morph/core/host_call.hpp>
#include <morph/forms/derive.hpp>
#include <morph/forms/engine/detail/text.hpp>
#include <morph/forms/engine/field_model.hpp>
#include <morph/forms/engine/form_session.hpp>
#include <morph/forms/engine/rules.hpp>
#include <morph/forms/engine/values.hpp>
#include <morph/forms/i18n.hpp>
#include <morph/reactive/control.hpp>
#include <morph/reactive/runtime.hpp>
#include <morph/reactive/signal.hpp>
#include <morph/render/i18n.hpp>
#include <morph/render/locale_format.hpp>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace morph::forms::detail::engine {

ValueContext const& SessionCore::values() const {
    static_cast<void>(_format.get());
    trackTexts();
    return _values;
}

std::string const& SessionCore::pattern(bool date) const {
    static_cast<void>(_format.get());
    return date ? _options.datePattern : _options.dateTimePattern;
}

void SessionCore::setFormat(render::NumericLocale locale, std::string datePattern, std::string dateTimePattern,
                            std::optional<int> displayOffsetMinutes) {
    if (displayOffsetMinutes) {
        _options.displayOffsetMinutes = *displayOffsetMinutes;
        _values.displayOffsetMinutes = *displayOffsetMinutes;
    }
    _options.locale = locale;
    _options.datePattern = std::move(datePattern);
    _options.dateTimePattern = std::move(dateTimePattern);
    _values.locale = locale;
    _format.set(_format.peek() + 1);
}

void SessionCore::setTranslations(render::TranslationProvider translations, std::string bcp47) {
    _options.translations = std::move(translations);
    _options.bcp47 = std::move(bcp47);
    _values.translations = _options.translations;
    _values.bcp47 = _options.bcp47;
    _texts.set(_texts.peek() + 1);
}

void SessionCore::beginProgrammatic() const {
    if (_beforeProgrammatic) {
        _beforeProgrammatic();
    }
}

void SessionCore::markProgrammatic() const {
    if (_programmatic) {
        _programmatic();
    }
}

async::Completion<std::string> SessionCore::sharedChoices(std::string const& action, std::string request) {
    std::string const key = action + '\n' + request;
    auto [completion, promise] = async::Completion<std::string>::makeSettleable(&_rt->owner());
    auto& fetches = *_fetches;
    if (auto const found = fetches.find(key); found != fetches.end()) {
        if (found->second->reply) {
            promise.resolve(*found->second->reply);
        } else {
            found->second->waiting.push_back(std::move(promise));
        }
        return std::move(completion);
    }
    auto fetch = std::make_shared<SharedFetch>();
    fetch->waiting.push_back(std::move(promise));
    fetches.emplace(key, fetch);
    // Takes the entry out before any waiter is told, so whatever asks next starts a fetch of its own. The map
    // is held weakly: a reply can arrive after the session is gone.
    auto const fail = [fetch, weak = std::weak_ptr<Fetches>{_fetches}, key](std::exception_ptr const& error) {
        if (auto const held = weak.lock()) {
            if (auto const found = held->find(key); found != held->end() && found->second == fetch) {
                held->erase(found);
            }
        }
        for (auto& waiter : std::exchange(fetch->waiting, {})) {
            waiter.reject(error);
        }
    };
    async::Completion<std::string> sent;
    try {
        sent = _choices(action, std::move(request));
    } catch (...) {
        // The host's fetcher threw instead of returning a Completion, so no reply is coming.
        fail(std::current_exception());
        return std::move(completion);
    }
    if (sent.state() == nullptr) {
        // An empty Completion attaches nothing and never settles, so no reply is coming either.
        fail(std::make_exception_ptr(std::runtime_error{"a host's call returned an empty Completion"}));
        return std::move(completion);
    }
    sent.then([fetch](std::string const& reply) {
            fetch->reply = reply;
            for (auto& waiter : std::exchange(fetch->waiting, {})) {
                waiter.resolve(reply);
            }
        })
        .onError(fail);
    return std::move(completion);
}

void SessionCore::forgetChoices() {
    std::erase_if(*_fetches, [](auto const& entry) { return entry.second->reply.has_value(); });
}

}  // namespace morph::forms::detail::engine

namespace morph::forms {

// NOLINTNEXTLINE(misc-no-recursion): an Object's or ObjectArray row's members are fields, to the model's depth.
namespace {

// What an untouched draft encodes to: the loaded amount itself where the draft shows it rounded, in the canonical
// unit's places or in another unit, so that a form saves back what it was given. @p entered is what the draft reads
// as.
Encoding asLoaded(Encoding entered, FieldSpec const& spec, std::optional<detail::engine::Json> const& wire) {
    if (!wire.has_value()) {
        return entered;
    }
    using detail::engine::SchemaReader;
    if (spec.kind == FieldKind::Number && (spec.readOnly || spec.computed || spec.derived)) {
        // Nobody can shorten what this field shows, so the places an entry may have do not bound it.
        auto const digits =
            wire->is_object() ? detail::engine::decimalObjectText(*wire) : detail::engine::numberText(*wire);
        return digits && entered.has_value() && !entered->has_value()
                   ? Encoding{WireValue{.json = *digits, .value = detail::engine::decimalValue(*digits)}}
                   : entered;
    }
    if (!entered.has_value() || !entered->has_value()) {
        return entered;
    }
    if (spec.kind == FieldKind::DateTime) {
        // The draft shows whole seconds.
        auto const* const text = wire->get_if<std::string>();
        auto const instant = text == nullptr ? std::nullopt : time::DateTime::fromIso8601(*text);
        bool const fraction = instant && std::chrono::floor<std::chrono::seconds>(instant->value) != instant->value;
        return fraction ? Encoding{WireValue{.json = detail::engine::quote(instant->toIso8601()),
                                             .value = ui::Value{*instant}}}
                        : entered;
    }
    if (spec.kind != FieldKind::Decimal && spec.kind != FieldKind::Quantity) {
        return entered;
    }
    auto const num = SchemaReader::signedOf(detail::engine::member(*wire, "num"));
    auto const den = SchemaReader::signedOf(detail::engine::member(*wire, "den"));
    auto const* const shown = (*entered)->value.asDecimal();
    if (!num || !den || *den == 0 || shown == nullptr) {
        return entered;
    }
    auto const own = SchemaReader::unsignedOf(detail::engine::member(*wire, "dp"));
    std::uint32_t const places =
        std::max(spec.decimalPlaces.value_or(0),
                 static_cast<std::uint32_t>(std::min<std::uint64_t>(own.value_or(0), math::kMaxDecimalPlaces)));
    math::Rational const loaded{math::Numerator{*num}, math::Denominator{*den}, math::DecimalPlaces{places}};
    if (loaded == shown->value) {
        return entered;
    }
    return WireValue{.json = R"({"num":)" + std::to_string(*num) + R"(,"den":)" + std::to_string(*den) + R"(,"dp":)" +
                             std::to_string(places) + "}",
                     .value = ui::Value{ui::Decimal{loaded}}};
}

}  // namespace

FieldState::FieldState(detail::engine::SessionCore& core MORPH_LIFETIMEBOUND,
                       FieldSpec const& spec MORPH_LIFETIMEBOUND, std::string path,
                       std::vector<std::unique_ptr<FieldState>> const* siblings, FieldState const* parent)
    : _core{&core},
      _spec{&spec},
      _path{std::move(path)},
      _siblings{siblings},
      _parent{parent},
      _text{core.runtime(), std::string{}},
      _unit{core.runtime(), spec.entryUnit},
      _places{core.runtime(), std::optional<std::uint32_t>{}},
      _wireVersion{core.runtime(), std::uint64_t{0}},
      _engaged{core.runtime(), false},
      _opened{core.runtime(), false},
      _narrow{core.runtime(), std::optional<std::vector<std::string>>{}},
      _rows{core.runtime(), std::vector<std::shared_ptr<RowState>>{}},
      _entered{core.runtime(), [this] { return computeEncoding(); }},
      _encoded{core.runtime(), [this] { return answerEncoding(); }},
      _error{core.runtime(),
             [this] -> std::optional<FieldError> {
                 Encoding const& encoding = _encoded.get();
                 if (encoding.has_value() && !encoding->has_value()) {
                     return encoding->error();
                 }
                 return std::nullopt;
             }},
      _visible{core.runtime(),
               [this] {
                   if (_spec->hidden) {
                       return false;
                   }
                   return _parent != nullptr ||
                          visibleVerdict(_core->model().rules(), _spec->name, _core->lookup()) != Tri::False;
               }},
      _readonly{core.runtime(),
                [this] {
                    if (_spec->readOnly || _spec->computed || _spec->derived ||
                        (_parent != nullptr && _parent->readonly().get())) {
                        return true;
                    }
                    return _parent == nullptr &&
                           readonlyVerdict(_core->model().rules(), _spec->name, _core->lookup()) == Tri::True;
                }},
      _required{core.runtime(),
                [this] {
                    return _spec->required ||
                           (_parent == nullptr &&
                            requiredVerdict(_core->model().rules(), _spec->name, _core->lookup()) == Tri::True);
                }},
      _offered{core.runtime(), [this] {
                   std::vector<ChoiceOption> const& all = _fetched ? _fetched->get() : _spec->enumOptions;
                   std::optional<std::vector<std::string>> const& keep = _narrow.get();
                   if (!keep.has_value()) {
                       return all;
                   }
                   std::vector<ChoiceOption> kept;
                   for (ChoiceOption const& option : all) {
                       if (std::ranges::find(*keep, option.valueJson) != keep->end()) {
                           kept.push_back(option);
                       }
                   }
                   return kept;
               }} {
    if (_spec->kind == FieldKind::Object) {
        for (FieldSpec const& child : _spec->children) {
            _members.push_back(std::make_unique<FieldState>(core, child, _path + "." + child.name, &_members, this));
        }
    }
}

std::string FieldState::label() const {
    _core->trackTexts();
    return resolveSlot(i18n::FieldSlot::Label, _spec->title);
}

std::string FieldState::retryLabel() const {
    _core->trackTexts();
    return render::resolveText(_core->options().translations, _core->options().bcp47, std::nullopt, "morph.retry",
                               "Try again");
}

std::string FieldState::memberLabel(FieldSpec const& member) const {
    _core->trackTexts();
    FormSessionOptions const& options = _core->options();
    if (auto const key = i18n::explicitFieldKey(member.i18nKey, i18n::FieldSlot::Label); key && options.translations) {
        if (auto hit = options.translations(*key, options.bcp47)) {
            return *std::move(hit);
        }
    }
    return member.title;
}

std::string FieldState::help() const {
    _core->trackTexts();
    return resolveSlot(i18n::FieldSlot::Help, _spec->help);
}

std::string FieldState::placeholder() const {
    if (!_placeholderOverride.empty()) {
        return _placeholderOverride;
    }
    if (_spec->placeholder.empty()) {
        return defaultPlaceholder(*_spec, _core->values().locale);
    }
    _core->trackTexts();
    return resolveSlot(i18n::FieldSlot::Placeholder, _spec->placeholder);
}

// NOLINTNEXTLINE(misc-no-recursion): an Object asks its members.
bool FieldState::blank() const {
    if (_spec->kind == FieldKind::Object) {
        if (_spec->truncated) {
            return detail::engine::trim(_text.get()).empty();
        }
        // A cleared member is sent, so the object holding it is not blank.
        // NOLINTNEXTLINE(misc-no-recursion): each member answers for itself.
        auto const sentBlank = [](auto const& entry) { return entry->blank() && !entry->sendsCleared(); };
        // A member the person cannot edit does not keep the object: once every other is empty, so is the object.
        auto const settled = [](auto const& entry) {
            FieldSpec const& spec = entry->spec();
            return spec.computed || spec.derived || spec.readOnly;
        };
        if (std::ranges::all_of(_members, settled)) {
            return std::ranges::all_of(_members, sentBlank);
        }
        // NOLINTNEXTLINE(misc-no-recursion): a member's own members, as deep as the schema nests
        return std::ranges::all_of(_members, [&](auto const& entry) { return settled(entry) || sentBlank(entry); });
    }
    if (_spec->kind == FieldKind::ObjectArray) {
        if (_spec->truncated) {
            return detail::engine::trim(_text.get()).empty() && !_engaged.get();
        }
        return _rows.get().empty() && !_engaged.get();
    }
    return detail::engine::trim(_text.get()).empty() && !loadedEmptyList();
}

bool FieldState::loadedEmptyList() const {
    static_cast<void>(_wireVersion.get());
    return _spec->kind == FieldKind::Array && _wire.has_value() && _wire->is_array() && _wire->get_array().empty();
}

bool FieldState::sendsCleared() const {
    return _spec->blankAs == BlankAs::Empty && _engaged.get() && !_required.get();
}

std::optional<std::string> FieldState::shownError() const {
    if (std::optional<FieldError> const& error = _error.get(); error.has_value()) {
        return error->message;
    }
    return _core->refusalOf(*this);
}

RuleOperand FieldState::ruleOperand() const { return operandOf(_encoded.get()); }

RuleOperand FieldState::operandOf(Encoding const& encoding) {
    if (!encoding.has_value()) {
        return RuleOperand{};
    }
    if (!encoding->has_value()) {
        return RuleOperand{.state = RuleOperand::State::Invalid, .value = {}};
    }
    return RuleOperand{.state = RuleOperand::State::Valid, .value = (*encoding)->value};
}

void FieldState::narrowOptions(std::optional<std::vector<std::string>> keep) {
    if (_narrow.peek() != keep) {
        _narrow.set(std::move(keep));
    }
}

void FieldState::openOptions() {
    if (!_opened.peek()) {
        _opened.set(true);
    }
    retryOptions();
}

// NOLINTNEXTLINE(misc-no-recursion): an Object's members and a row's cells are fields.
void FieldState::reloadOptions() {
    if (_optionsQuery != nullptr && !_optionsQuery->pending()) {
        if (inRow()) {
            // The rows share one reply: without this the refetch would be answered with the one it has.
            _core->forgetChoices();
        }
        _optionsQuery->refetch();
    }
    for (auto const& entry : _members) {
        entry->reloadOptions();
    }
    for (auto const& row : _rows.peek()) {
        for (auto const& cell : row->fields()) {
            cell->reloadOptions();
        }
    }
}

void FieldState::retryOptions() {
    if (_optionsQuery != nullptr && !_optionsQuery->pending() && _optionsQuery->error() != nullptr) {
        _optionsQuery->refetch();
    }
}

void FieldState::switchUnit(std::size_t index) {
    std::size_t const current = _unit.peek();
    if (index >= _spec->units.size() || index == current || current >= _spec->units.size()) {
        return;
    }
    UnitOption target = _spec->units.at(index);
    if (index == 0 && _places.peek().has_value()) {
        target.decimals = std::min(*_places.peek(), math::kMaxDecimalPlaces);
    }
    std::string draft = _text.peek();
    UnitOption from = _spec->units.at(current);
    if (showsLoaded()) {
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access): `showsLoaded` is false without a loaded value.
        draft = decodeScalar(*_spec, *_wire, _core->values(), _places.peek(), index);
        from = target;
    }
    auto converted = convertDraft(draft, from, target, _core->values().locale);
    _core->runtime().batch([&] {
        _unit.set(index);
        if (!detail::engine::trim(_text.peek()).empty()) {
            // A draft that is no number, or is too large to convert, is kept for the person to correct.
            _text.set(converted.value_or(_text.peek()));
        }
    });
}

bool FieldState::showsLoaded() const {
    if (!_wire.has_value()) {
        return false;
    }
    std::size_t const unit = _unit.peek();
    std::string const shown = decodeScalar(*_spec, *_wire, _core->values(), _places.peek(), unit);
    if (shown.empty() || _text.peek() == shown) {
        return !shown.empty();
    }
    // A unit switch writes the draft grouped.
    return unit < _spec->units.size() &&
           convertDraft(shown, _spec->units.at(unit), _spec->units.at(unit), _core->values().locale) == _text.peek();
}

void FieldState::showAtPlaces(std::optional<std::uint32_t> places) {
    // Places are the canonical unit's: a draft in another unit is not written at them.
    bool const again = _unit.peek() == 0 && showsLoaded();
    _core->runtime().batch([&] {
        _places.set(places);
        if (again) {
            // NOLINTNEXTLINE(bugprone-unchecked-optional-access): `showsLoaded` is false without a loaded value.
            _text.set(decodeScalar(*_spec, *_wire, _core->values(), places, 0));
        }
    });
}

void FieldState::keepWire(detail::engine::Json const* value) {
    bool const exact = _spec->kind == FieldKind::Number || _spec->kind == FieldKind::Decimal ||
                       _spec->kind == FieldKind::Quantity || _spec->kind == FieldKind::DateTime ||
                       _spec->kind == FieldKind::Array;
    if (exact && value != nullptr && !value->is_null()) {
        _wire = *value;
    } else {
        _wire.reset();
    }
    _wireVersion.set(_wireVersion.peek() + 1);
}

// NOLINTNEXTLINE(misc-no-recursion): an Object's members and a row's are fields.
void FieldState::forgetWire() {
    // A draft that still shows the loaded value goes on sending it exactly; one that was changed and saved does not
    // stand for it any more, whatever is typed next.
    if (_wire.has_value() && !(loadedEmptyList() && detail::engine::trim(_text.peek()).empty()) && !showsLoaded()) {
        keepWire(nullptr);
    }
    for (auto const& entry : _members) {
        entry->forgetWire();
    }
    for (auto const& row : _rows.peek()) {
        for (auto const& cell : row->fields()) {
            cell->forgetWire();
        }
    }
}

// NOLINTNEXTLINE(misc-no-recursion): an Object's members and a row's are fields.
void FieldState::collectRespelled(std::vector<FieldState*>& out, bool instants) {
    if (respells(instants)) {
        out.push_back(this);
    }
    for (auto const& entry : _members) {
        entry->collectRespelled(out, instants);
    }
    for (auto const& row : _rows.peek()) {
        for (auto const& cell : row->fields()) {
            cell->collectRespelled(out, instants);
        }
    }
}

bool FieldState::respells(bool instants) const noexcept {
    bool const list = _spec->kind == FieldKind::Array && _spec->itemType == "number";
    bool const instant = _spec->kind == FieldKind::DateTime || _spec->kind == FieldKind::EpochDateTime;
    return list || (instants && instant);
}

std::optional<detail::engine::Json> FieldState::readAs(std::string const& text) const {
    Encoding const encoding = encodeScalar(*_spec, text, 0, _core->values(), std::nullopt);
    return encoding.has_value() && encoding->has_value() ? detail::engine::parseJson((*encoding)->json) : std::nullopt;
}

std::string FieldState::spelled(detail::engine::Json const& value) const {
    return decodeScalar(*_spec, value, _core->values());
}

void FieldState::showSpelled(detail::engine::Json const& value) { _text.set(spelled(value)); }

FieldState* FieldState::member(std::string_view name) const noexcept {
    auto const found = std::ranges::find_if(_members, [&](auto const& entry) { return entry->spec().name == name; });
    return found == _members.end() ? nullptr : found->get();
}

void FieldState::userWrite(std::function<void()> const& write) {
    if (auto const& around = _core->options().userWrite) {
        around(write);
    } else {
        write();
    }
}

std::uint64_t FieldState::addRow() {
    if (_spec->kind != FieldKind::ObjectArray || _spec->truncated) {
        return 0;
    }
    auto row = std::make_shared<RowState>(*_core, *_spec, _path, _nextRowKey++, this);
    row->start();
    std::uint64_t const key = row->key();
    userWrite([&] {
        _core->runtime().batch([&] {
            _rows.mutate([&](auto& rows) { rows.push_back(std::move(row)); });
            _engaged.set(true);
        });
    });
    return key;
}

std::uint64_t FieldState::insertRow(std::size_t position) {
    if (_spec->kind != FieldKind::ObjectArray || _spec->truncated) {
        return 0;
    }
    auto row = std::make_shared<RowState>(*_core, *_spec, _path, _nextRowKey++, this);
    row->start();
    std::uint64_t const key = row->key();
    userWrite([&] {
        _core->runtime().batch([&] {
            _rows.mutate([&](auto& rows) {
                auto const offset = static_cast<std::ptrdiff_t>(std::min(position, rows.size()));
                rows.insert(rows.begin() + offset, std::move(row));
            });
            _engaged.set(true);
        });
    });
    return key;
}

std::vector<RemovedRow> FieldState::removeRows(std::span<std::uint64_t const> keys) {
    std::vector<RemovedRow> removed;
    std::vector<std::shared_ptr<RowState>> const& rows = _rows.peek();
    for (std::size_t at = 0; at < rows.size(); ++at) {
        if (std::ranges::contains(keys, rows.at(at)->key())) {
            removed.push_back(RemovedRow{.position = at, .row = rows.at(at)});
        }
    }
    if (!removed.empty()) {
        userWrite([&] {
            _rows.mutate([&](auto& held) {
                std::erase_if(held, [&](auto const& row) { return std::ranges::contains(keys, row->key()); });
            });
        });
    }
    return removed;
}

void FieldState::restoreRows(std::vector<RemovedRow> rows) {
    if (rows.empty()) {
        return;
    }
    userWrite([&] {
        _core->runtime().batch([&] {
            _rows.mutate([&](auto& held) {
                for (RemovedRow& removed : rows) {
                    auto const offset = static_cast<std::ptrdiff_t>(std::min(removed.position, held.size()));
                    held.insert(held.begin() + offset, std::move(removed.row));
                }
            });
            _engaged.set(true);
        });
    });
}

std::string FieldState::snapshot() const {
    std::string out;
    appendSnapshot(out);
    return out;
}

bool FieldState::encodesLike(detail::engine::Json const* value) const {
    if (_spec->truncated || _spec->kind == FieldKind::Object || _spec->kind == FieldKind::ObjectArray) {
        return false;
    }
    bool const present = value != nullptr && !value->is_null();
    // The record's value is read in the unit the draft is in, not the entry unit: an encoding is not reduced and
    // depends on the unit, so the same amount typed in a unit the person switched to encodes alike only there.
    std::size_t const unit = _unit.peek();
    std::string const draft =
        present ? decodeScalar(*_spec, *value, _core->values(), _places.peek(), unit) : std::string{};
    Encoding const incoming =
        asLoaded(encodeScalar(*_spec, draft, unit, _core->values(), _places.peek()), *_spec,
                 present ? std::optional<detail::engine::Json>{*value} : std::optional<detail::engine::Json>{});
    Encoding const& current = _encoded.peek();
    if (incoming.has_value() != current.has_value()) {
        return false;
    }
    if (!incoming.has_value()) {
        return true;
    }
    return incoming->has_value() && current->has_value() && (*incoming)->json == (*current)->json;
}

namespace {

// @p value as @p spec's wire form: a plain number, or its text, in a Decimal or Quantity field is its exact value in
// the canonical unit, and a whole number's text in an Integer field is the number. Any other value is returned as it
// is.
detail::engine::Json exactOf(FieldSpec const& spec, detail::engine::Json const& value) {
    using detail::engine::Json;
    bool const exact = spec.kind == FieldKind::Decimal || spec.kind == FieldKind::Quantity;
    if (!exact && spec.kind != FieldKind::Integer) {
        return value;
    }
    auto const* const typed = value.get_if<std::string>();
    std::optional<std::string> const text = typed != nullptr ? std::optional{std::string{detail::engine::trim(*typed)}}
                                                             : detail::engine::numberText(value);
    if (!text) {
        return value;
    }
    if (!exact) {
        auto whole = detail::engine::isCanonicalInteger(*text) ? detail::engine::parseJson(*text) : std::nullopt;
        return whole ? *std::move(whole) : value;
    }
    auto const amount = render::parseDecimal(*text, render::NumericLocale{});
    if (!amount) {
        return value;
    }
    Json made;
    // NOLINTBEGIN(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access): the subscript adds the member
    made["num"] = detail::engine::integer(amount->numerator);
    made["den"] = detail::engine::integer(amount->denominator);
    made["dp"] = detail::engine::integer(spec.decimalPlaces.value_or(0));
    // NOLINTEND(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
    return made;
}

// Whether @p value, which is neither null nor an empty text or list, has no draft in a field of @p spec.
bool blankDraft(FieldSpec const& spec, detail::engine::Json const& value, ValueContext const& context) {
    auto const* const text = value.get_if<std::string>();
    if (value.is_null() || (text != nullptr && text->empty()) || (value.is_array() && value.get_array().empty())) {
        return false;
    }
    return decodeScalar(spec, value, context).empty();
}

}  // namespace

std::expected<void, std::string> FieldState::edit(detail::engine::Json const& value) {
    if (!value.is_null() && !_spec->truncated) {
        if (_spec->kind == FieldKind::Object && !value.is_object()) {
            return std::unexpected(std::string{"an object field takes a JSON object"});
        }
        if (_spec->kind == FieldKind::ObjectArray && !value.is_array()) {
            return std::unexpected(std::string{"a list field takes a JSON array"});
        }
    }
    using detail::engine::Json;
    Json const read = exactOf(*_spec, value);
    // A value the field cannot show would empty it, and lose what it held without a word.
    bool const scalar = !_spec->truncated && _spec->kind != FieldKind::Object && _spec->kind != FieldKind::ObjectArray;
    if (scalar && blankDraft(*_spec, read, _core->values())) {
        return std::unexpected(std::string{"it is not a value this field takes"});
    }
    _core->runtime().batch([&] { load(&read); });
    return {};
}

// NOLINTNEXTLINE(misc-no-recursion,readability-function-cognitive-complexity)
void FieldState::load(detail::engine::Json const* value) {
    using detail::engine::Json;
    bool const present = value != nullptr && !value->is_null();
    if (_spec->truncated) {
        _text.set(present ? detail::engine::toJson(*value) : std::string{});
        _engaged.set(present && value->is_array());
        return;
    }
    if (_spec->kind == FieldKind::Object) {
        for (auto const& entry : _members) {
            entry->load(present ? detail::engine::member(*value, entry->spec().name) : nullptr);
        }
        return;
    }
    if (_spec->kind == FieldKind::ObjectArray) {
        std::vector<std::shared_ptr<RowState>> loaded;
        if (present && value->is_array()) {
            for (Json const& element : value->get_array()) {
                auto row = std::make_shared<RowState>(*_core, *_spec, _path, _nextRowKey++, this);
                for (auto const& cell : row->fields()) {
                    cell->load(detail::engine::member(element, cell->spec().name));
                }
                row->start();
                loaded.push_back(std::move(row));
            }
        }
        _rows.set(std::move(loaded));
        _engaged.set(present && value->is_array());
        return;
    }
    keepWire(value);
    // The wire value is in the canonical unit; the draft is shown in the entry unit.
    std::size_t const unit = _spec->entryUnit;
    std::string draft = present ? decodeScalar(*_spec, *value, _core->values(), _places.peek(), unit) : std::string{};
    _loadedText = draft;
    _text.set(std::move(draft));
    _unit.set(unit);
    // A stored string or `null` (cleared) reloads engaged, so a blank draft is sent as cleared again.
    _engaged.set(_spec->blankAs == BlankAs::Empty && value != nullptr && (value->is_null() || value->is_string()));
}

// NOLINTNEXTLINE(misc-no-recursion): an Object clears its members.
void FieldState::clear() {
    keepWire(nullptr);
    _text.set(std::string{});
    _unit.set(_spec->entryUnit);
    _engaged.set(false);
    for (auto const& entry : _members) {
        entry->clear();
    }
    _rows.set({});
}

// NOLINTNEXTLINE(misc-no-recursion): an Object starts its members.
void FieldState::start() {
    for (auto const& entry : _members) {
        entry->start();
    }
    if (_spec->blankAs == BlankAs::Empty) {
        _engage = std::make_unique<reactive::Effect>(_core->runtime(), [this] {
            if (!detail::engine::trim(_text.get()).empty() && !_engaged.peek()) {
                _engaged.set(true);
            }
        });
    }
    if (_spec->kind == FieldKind::Choice && _spec->choice.has_value() && _core->choices()) {
        reactive::Runtime& runtime = _core->runtime();
        // A row's member shares its fetches with every row asking the same: a column of rows over five materials
        // fetches five times.
        _optionsQuery = std::make_unique<reactive::Query<std::string, std::string>>(
            runtime,
            [this](std::string const& request) {
                return inRow() ? _core->sharedChoices(_spec->choice->optionsAction, request)
                               : _core->choices()(_spec->choice->optionsAction, request);
            },
            [this] { return optionsRequest(); });
        _fetched = std::make_unique<reactive::Computed<std::vector<ChoiceOption>>>(runtime, [this] {
            std::optional<std::string> const& reply = _optionsQuery->value();
            return reply.has_value() ? parseOptions(*reply, *_spec->choice) : std::vector<ChoiceOption>{};
        });
        _clearStale = std::make_unique<reactive::Effect>(runtime, [this] { clearStaleSelection(); });
    }
}

// NOLINTNEXTLINE(misc-no-recursion): an Object's members and a row's cells are fields.
void FieldState::appendSnapshot(std::string& out) const {
    if (_spec->computed || _spec->derived) {
        out += "=;";
        return;
    }
    std::string text = _text.peek();
    if (respells(true)) {
        // What the text says, not how: a change of the format writes the text again and is no edit.
        _core->runtime().untracked([&] {
            Encoding const encoding = encodeScalar(*_spec, text, 0, _core->values(), std::nullopt);
            if (encoding.has_value() && encoding->has_value()) {
                text = (*encoding)->json;
            }
        });
    }
    out += std::to_string(text.size());
    out += ':';
    out += text;
    out += std::to_string(_unit.peek());
    out += _engaged.peek() ? '+' : '-';
    for (auto const& entry : _members) {
        entry->appendSnapshot(out);
    }
    for (auto const& row : _rows.peek()) {
        out += '#';
        for (auto const& cell : row->fields()) {
            cell->appendSnapshot(out);
        }
    }
    out += ';';
}

std::string FieldState::resolveSlot(i18n::FieldSlot slot, std::string const& literal) const {
    auto const& translations = _core->options().translations;
    std::string_view const locale = _core->options().bcp47;
    auto const explicitKey = i18n::explicitFieldKey(_spec->i18nKey, slot);
    if (_parent == nullptr) {
        return render::resolveText(translations, locale, explicitKey,
                                   i18n::fieldKey(_core->model().actionType(), _spec->name, slot), literal);
    }
    if (translations && explicitKey) {
        if (auto hit = translations(*explicitKey, locale)) {
            return *std::move(hit);
        }
    }
    return literal;
}

FieldState* FieldState::sibling(std::string_view name) const {
    if (_siblings != nullptr) {
        auto const found =
            std::ranges::find_if(*_siblings, [&](auto const& entry) { return entry->spec().name == name; });
        if (found != _siblings->end()) {
            return found->get();
        }
    }
    return _parent != nullptr ? _core->topLevel(name) : nullptr;
}

std::optional<std::string> FieldState::optionsRequest() const {
    if (_core->held() || (inRow() && !_opened.get())) {
        return std::nullopt;
    }
    std::string body = "{";
    bool first = true;
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access): only a Choice asks, and a Choice has its spec.
    for (std::string const& parent : _spec->choice.value().dependsOn) {
        FieldState const* const source = sibling(parent);
        if (source == nullptr) {
            return std::nullopt;
        }
        Encoding const& encoding = source->encoded().get();
        if (!encoding.has_value() || !encoding->has_value()) {
            return std::nullopt;
        }
        body += (first ? "" : ",") + detail::engine::quote(parent) + ":" + (*encoding)->json;
        first = false;
    }
    return body + "}";
}

std::optional<std::string> optionSpelled(std::vector<ChoiceOption> const& options, std::string const& text) {
    std::string const quoted = detail::engine::quote(text);
    for (auto const& matches :
         {std::function<bool(ChoiceOption const&)>{[&](auto const& one) { return one.valueJson == text; }},
          std::function<bool(ChoiceOption const&)>{[&](auto const& one) { return one.valueJson == quoted; }},
          std::function<bool(ChoiceOption const&)>{[&](auto const& one) { return one.label == text; }}}) {
        if (auto const found = std::ranges::find_if(options, matches); found != options.end()) {
            return found->valueJson;
        }
    }
    return std::nullopt;
}

void FieldState::chooseSpelled(std::string const& text, std::string meanwhile) {
    openOptions();
    std::optional<std::string> found = _core->runtime().untracked([&] { return optionSpelled(options(), text); });
    _spelled.reset();
    if (!found) {
        _spelled.emplace(text, meanwhile);
    }
    _text.set(found ? std::move(*found) : std::move(meanwhile));
}

void FieldState::settleSpelled(std::vector<ChoiceOption> const& options) {
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access): called only while a spelled text waits
    auto const [text, meanwhile] = *std::exchange(_spelled, std::nullopt);
    // Something else was entered since.
    if (_text.peek() != meanwhile) {
        return;
    }
    if (std::optional<std::string> found = optionSpelled(options, text)) {
        _text.set(std::move(*found));
    }
}

void FieldState::clearStaleSelection() {
    // Nobody could choose another value here, so the record's own stays whatever is offered.
    if (_readonly.get()) {
        return;
    }
    if (_optionsQuery->pending() || _optionsQuery->error() != nullptr) {
        return;
    }
    // An idle query (a parent is blank or does not encode) fetched nothing to judge the selection against.
    std::optional<std::string> const request = optionsRequest();
    if (!request.has_value()) {
        return;
    }
    std::vector<ChoiceOption> const& current = _fetched->get();
    if (_spelled) {
        settleSpelled(current);
    }
    std::string_view const selected = detail::engine::trim(_text.get());
    if (selected.empty() ||
        std::ranges::any_of(current, [&](ChoiceOption const& option) { return option.valueJson == selected; })) {
        return;
    }
    if (_core->options().keepsLoadedChoice && selected == detail::engine::trim(_loadedText)) {
        return;
    }
    _core->runtime().batch([&] {
        _core->beginProgrammatic();
        _text.set(std::string{});
        _core->markProgrammatic();
    });
}

// NOLINTNEXTLINE(misc-no-recursion): an Object or a row encodes its members.
std::expected<std::string, FieldError> FieldState::encodeMembers(
    std::span<std::unique_ptr<FieldState> const> members) const {
    std::string json = "{";
    bool first = true;
    for (auto const& entry : members) {
        Encoding const& encoding = entry->encoded().get();
        if (!encoding.has_value()) {
            if (entry->sendsCleared()) {
                json += (first ? "" : ",") + detail::engine::quote(entry->spec().name) + ":null";
                first = false;
                continue;
            }
            if (entry->spec().required) {
                return std::unexpected(fieldError("incomplete", _core->values()));
            }
            continue;
        }
        if (!encoding->has_value()) {
            return std::unexpected(encoding->error());
        }
        json += (first ? "" : ",") + detail::engine::quote(entry->spec().name) + ":" + (*encoding)->json;
        first = false;
    }
    return json + "}";
}

// NOLINTNEXTLINE(misc-no-recursion,readability-function-cognitive-complexity)
Encoding FieldState::computeEncoding() const {
    if (_spec->truncated) {
        std::string_view const draft = detail::engine::trim(_text.get());
        bool const array = _spec->kind == FieldKind::ObjectArray;
        if (draft.empty() && !_engaged.get()) {
            return (array && _spec->required) ? Encoding{WireValue{.json = "[]", .value = ui::Value{ui::ValueList{}}}}
                                              : Encoding{};
        }
        if (array && (draft == "[]" || draft.empty())) {
            return WireValue{.json = "[]", .value = ui::Value{ui::ValueList{}}};
        }
        return std::unexpected(fieldError("unrepresentable", _core->values()));
    }
    if (_spec->kind == FieldKind::Object) {
        if (blank()) {
            // A required object of checkboxes alone is complete as it stands, each one unchecked.
            bool const answered =
                _spec->required && !_members.empty() && std::ranges::all_of(_members, [](auto const& entry) {
                    return entry->spec().kind == FieldKind::Boolean && entry->spec().required;
                });
            auto untouched = answered ? encodeMembers(_members) : std::unexpected(FieldError{});
            return untouched ? Encoding{WireValue{.json = *std::move(untouched), .value = ui::Value{}}} : std::nullopt;
        }
        auto json = encodeMembers(_members);
        if (!json) {
            return std::unexpected(json.error());
        }
        return WireValue{.json = *std::move(json), .value = ui::Value{}};
    }
    if (_spec->kind == FieldKind::ObjectArray) {
        auto const& rows = _rows.get();
        if (rows.empty() && !_engaged.get() && !_spec->required) {
            return std::nullopt;
        }
        std::string json = "[";
        for (std::size_t i = 0; i < rows.size(); ++i) {
            auto row = encodeMembers(rows.at(i)->fields());
            if (!row) {
                return std::unexpected(row.error());
            }
            json += (i == 0 ? "" : ",") + *row;
        }
        return WireValue{.json = json + "]", .value = ui::Value{}};
    }
    if (detail::engine::trim(_text.get()).empty() && loadedEmptyList()) {
        return WireValue{.json = "[]", .value = ui::Value{ui::ValueList{}}};
    }
    Encoding entered = encodeScalar(*_spec, _text.get(), _unit.get(), _core->values(), _places.get());
    if (_spec->maxValueBytes != 0 && entered.has_value() && entered->has_value() &&
        (*entered)->json.size() > _spec->maxValueBytes) {
        return std::unexpected(fieldError("too-long", _core->values()));
    }
    static_cast<void>(_wireVersion.get());
    return showsLoaded() ? asLoaded(std::move(entered), *_spec, _wire) : entered;
}

Encoding FieldState::answerEncoding() const {
    if (_spec->kind == FieldKind::Boolean && !_spec->required && _parent == nullptr &&
        detail::engine::trim(_text.get()).empty()) {
        // A checkbox always shows a definite state, so a box a `requiredWhen` makes required answers `false` while
        // unchecked, as one the schema requires does. The rule reads every field as entered, this one as the blank it
        // is here: no field's answer is read, so boxes whose rules name each other, or themselves, form no cycle.
        RuleLookup const entered = [this](std::string_view name) {
            FieldState const* const field = name == _spec->name ? nullptr : _core->topLevel(name);
            return field == nullptr ? RuleOperand{} : operandOf(field->_entered.get());
        };
        if (requiredVerdict(_core->model().rules(), _spec->name, entered) == Tri::True) {
            return WireValue{.json = "false", .value = ui::Value{false}};
        }
    }
    return _entered.get();
}

FormSession::FormSession(reactive::Runtime& runtime MORPH_LIFETIMEBOUND, FormModel model, Submitter submit,
                         ChoiceFetcher choices, FormSessionOptions options)
    : _core{std::make_unique<detail::engine::SessionCore>(runtime, std::move(model), std::move(choices),
                                                          std::move(options))},
      _submit{std::move(submit)},
      _assembled{runtime, [this] { return assemble(); }},
      _ready{runtime,
             [this] {
                 std::optional<std::string> const& assembled = _assembled.get();
                 if (!assembled.has_value()) {
                     return false;
                 }
                 auto const& accepts = _core->options().accepts;
                 return !accepts || accepts(*assembled);
             }},
      _body{runtime, [this] { return _ready.get() ? _assembled.get() : std::optional<std::string>{}; }},
      _mutation{runtime, [this](std::string body) { return send(std::move(body)); }},
      _attempts{runtime, std::uint64_t{0}},
      _heldEditsVersion{runtime, std::uint64_t{0}},
      _loadGeneration{runtime, std::uint64_t{0}},
      _loads{runtime, std::uint64_t{0}},
      _record{runtime, std::uint64_t{0}},
      _outcomeRecord{runtime, std::uint64_t{0}},
      _refusals{runtime, std::map<std::string, Refused, std::less<>>{}},
      _deriveState{runtime, DeriveState::Current},
      _deriveFailing{runtime, false} {
    if (!_submit) {
        throw std::invalid_argument{"FormSession: a Submitter is required"};
    }
    for (FieldSpec const& spec : _core->model().fields()) {
        _fields.push_back(std::make_unique<FieldState>(*_core, spec, spec.name, &_fields, nullptr));
    }
    _core->adopt(&_fields);
    _core->onProgrammatic(
        [this] {
            std::optional<std::string> const& before = _body.peek();
            _programmaticOverSeen = (before.has_value() && before == _lastSubmitted) || snapshots() == _seenSnapshots;
        },
        [this] {
            if (_programmaticOverSeen) {
                markSeen();
            }
        });
    for (std::size_t i = 0; i < _core->model().groups().size(); ++i) {
        _collapsed.push_back(std::make_unique<reactive::Signal<bool>>(runtime, false));
        _tabs.push_back(std::make_unique<reactive::Signal<std::size_t>>(runtime, std::size_t{0}));
    }
    for (auto const& field : _fields) {
        field->start();
    }
    markLoaded();
    _seenSnapshots = snapshots();
    _autoSubmit = std::make_unique<reactive::Effect>(runtime, [this] { autoSubmit(); });
    _acceptSent = std::make_unique<reactive::Effect>(runtime, [this, &runtime] {
        static_cast<void>(_mutation.successCount());
        runtime.untracked([&] { acceptSent(); });
    });
    _core->onRefusal([this](FieldState const& state) { return refusalOf(state); });
    _refused = std::make_unique<reactive::Effect>(runtime, [this, &runtime] {
        std::uint64_t const successes = _mutation.successCount();
        std::exception_ptr const error = _mutation.error();
        runtime.untracked([&] { takeFieldErrors(successes, error); });
    });
}

// The separator of a list of numbers follows the locale's decimal separator, so the same text would read as another
// list: such a draft is written again from the list it held.
void FormSession::setFormat(render::NumericLocale locale, std::string datePattern, std::string dateTimePattern,
                            std::optional<int> displayOffsetMinutes) {
    bool const moved = displayOffsetMinutes.value_or(options().displayOffsetMinutes) != options().displayOffsetMinutes;
    std::vector<FieldState*> targets;
    // Drafts and recorded texts, each with the value it was read as, in the order they are written again.
    std::vector<std::pair<FieldState*, detail::engine::Json>> drafts;
    std::vector<std::tuple<FieldState const*, std::string*, detail::engine::Json>> recorded;
    runtime().untracked([&] {
        for (auto const& field : _fields) {
            field->collectRespelled(targets, moved);
        }
        // NOLINTNEXTLINE(misc-const-correctness): `drafts` keeps it to write to.
        for (FieldState* const target : targets) {
            for (LoadedCells* const cells : {&_loadedCells, &_sentCells}) {
                auto const cell = cells->find(target->path());
                if (cell == cells->end()) {
                    continue;
                }
                if (auto value = target->readAs(cell->second.text)) {
                    recorded.emplace_back(target, &cell->second.text, *std::move(value));
                }
            }
            if (auto value = target->readAs(target->draft())) {
                drafts.emplace_back(target, *std::move(value));
            }
        }
    });
    writeKeepingLoaded({}, [&] {
        _core->setFormat(locale, std::move(datePattern), std::move(dateTimePattern), displayOffsetMinutes);
        for (auto const& [field, value] : drafts) {
            field->showSpelled(value);
        }
        // Reverting a field after the change writes what the record holds in the new format.
        for (auto const& [field, text, value] : recorded) {
            *text = field->spelled(value);
        }
    });
}

FormSessionOptions const& FormSession::trackedOptions() const {
    _core->trackTexts();
    return _core->options();
}

std::optional<std::size_t> FormSession::rowIndexOf(std::string_view digits) {
    std::size_t parsed = 0;
    char const* const end = std::to_address(digits.end());
    auto const result = std::from_chars(std::to_address(digits.begin()), end, parsed);
    if (digits.empty() || result.ec != std::errc{} || result.ptr != end) {
        return std::nullopt;
    }
    return parsed;
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): one sequential pass whose steps share its running state; splitting it would thread that state through parameters.
FieldState& FormSession::field(std::string_view path) const {
    FieldState* current = nullptr;
    std::span<std::unique_ptr<FieldState> const> scope = _fields;
    std::string_view rest = path;
    auto const missing = [&] { return std::out_of_range{"FormSession::field: no field '" + std::string{path} + "'"}; };
    while (!rest.empty()) {
        auto const dot = rest.find('.');
        std::string_view segment = rest.substr(0, dot);
        rest = dot == std::string_view::npos ? std::string_view{} : rest.substr(dot + 1);
        std::optional<std::size_t> index;
        if (auto const bracket = segment.find('['); bracket != std::string_view::npos) {
            if (!segment.ends_with(']')) {
                throw missing();
            }
            index = rowIndexOf(segment.substr(bracket + 1, segment.size() - bracket - 2));
            if (!index.has_value()) {
                throw missing();
            }
            segment = segment.substr(0, bracket);
        }
        std::optional<std::uint64_t> key;
        if (auto const hash = segment.find('#'); hash != std::string_view::npos && !index.has_value()) {
            std::optional<std::size_t> const parsed = rowIndexOf(segment.substr(hash + 1));
            if (!parsed.has_value()) {
                throw missing();
            }
            key = static_cast<std::uint64_t>(*parsed);
            segment = segment.substr(0, hash);
        }
        auto const found =
            std::ranges::find_if(scope, [&](auto const& entry) { return entry->spec().name == segment; });
        if (found == scope.end()) {
            throw missing();
        }
        current = found->get();
        if (key.has_value()) {
            auto const& rows = current->rows();
            auto const row = std::ranges::find(rows, *key, &RowState::key);
            if (row == rows.end() || rest.empty()) {
                throw missing();
            }
            scope = (*row)->fields();
        } else if (index.has_value()) {
            auto const& rows = current->rows();
            if (*index >= rows.size() || rest.empty()) {
                throw missing();
            }
            scope = rows.at(*index)->fields();
        } else {
            scope = current->members();
            if (!rest.empty() && scope.empty()) {
                throw missing();
            }
        }
    }
    if (current == nullptr) {
        throw missing();
    }
    return *current;
}

void FormSession::submit() {
    // A hook ends an edit not yet committed (a grid's open cell editor), so the body sent holds it.
    auto const hooks = _beforeSubmit;
    for (auto const& [hookId, hook] : hooks) {
        if (hook) {
            hook();
        }
    }
    std::optional<std::string> const body = _body.peek();
    if (!body.has_value()) {
        return;
    }
    rememberSent();
    // While a submission is in flight the Exclusive mutation refuses the run: the body in flight becomes the one
    // automatic submission compares with, so the body asked for here is still sent once it settles, even when a
    // load or a programmatic change had marked it as seen.
    // Set before the run, which may settle before it returns.
    _lastSubmitted = body;
    auto seenSnapshots = std::exchange(_seenSnapshots, snapshots());
    auto inFlight = std::exchange(_runBody, body);
    if (_mutation.run(*body)) {
        _attempts.set(_attempts.peek() + 1);
    } else {
        _lastSubmitted = inFlight;
        _seenSnapshots = std::move(seenSnapshots);
        _runBody = std::move(inFlight);
    }
}

void FormSession::newRecord() {
    _heldRefill.clear();
    _record.set(_record.peek() + 1);
    // A refusal is about the record that was sent; the record loaded now was not.
    _refusals.set({});
}

async::Completion<std::string> FormSession::send(std::string body) {
    std::optional<Waiting> const via = std::exchange(_via, std::nullopt);
    std::uint64_t const record = via ? via->record : _record.peek();
    Submitter const& submit = via ? via->target.submit : _submit;
    auto [completion, promise] = async::Completion<std::string>::makeSettleable(&runtime().owner());
    auto const settle = std::make_shared<async::Completion<std::string>::Promise>(std::move(promise));
    // The record is noted as the call settles, before the mutation applies its outcome: every Effect the outcome
    // wakes then reads which record it is about, in whatever order they run.
    async::callHost(runtime().owner(), [&] { return submit(_core->model().actionType(), std::move(body)); })
        .then(_submitScope,
              [this, record, settle](std::string const& reply) {
                  _outcomeRecord.set(record);
                  settle->resolve(reply);
              })
        .onError(_submitScope, [this, record, settle](std::exception_ptr const& error) {
            _outcomeRecord.set(record);
            settle->reject(error);
        });
    return std::move(completion);
}

void FormSession::prefill(std::string_view bodyJson) {
    auto const dom = detail::engine::parseJson(bodyJson);
    if (!dom || !dom->is_object()) {
        return;
    }
    holdUnsent();
    runtime().batch([&] {
        for (auto const& field : _fields) {
            field->load(detail::engine::member(*dom, field->spec().name));
        }
        noteRecord(*dom);
        // Every field is replaced, so no edit is left to send.
        markSeen();
    });
    dropRoundsSent();
    markLoaded();
    newRecord();
}

void FormSession::refill(std::string_view bodyJson) {
    auto const dom = detail::engine::parseJson(bodyJson);
    if (!dom || !dom->is_object()) {
        return;
    }
    std::vector<std::size_t> indexes;
    for (std::size_t index = 0; index < _fields.size(); ++index) {
        std::string const now = _fields.at(index)->snapshot();
        if (now == _loaded.at(index)) {
            indexes.push_back(index);
            continue;
        }
        // The reply's effects are applied before the submission is settled here: what the record now says of a field
        // still holding what was sent is kept until then. A record that says what it said before the submission is a
        // read older than it.
        if (_mutation.pending() && index < _sent.size() && now == _sent.at(index) &&
            recordText(*dom, index) != _recordTexts.at(index)) {
            detail::engine::Json const* const incoming = detail::engine::member(*dom, _fields.at(index)->spec().name);
            _heldRefill.insert_or_assign(
                index, incoming == nullptr ? std::optional<detail::engine::Json>{} : std::optional{*incoming});
        }
    }
    noteRecord(*dom);
    refillFields(indexes,
                 [&](std::size_t index) { return detail::engine::member(*dom, _fields.at(index)->spec().name); });
}

std::string FormSession::recordText(detail::engine::Json const& record, std::size_t index) const {
    detail::engine::Json const* const value = detail::engine::member(record, _fields.at(index)->spec().name);
    return value == nullptr ? std::string{} : detail::engine::toJson(*value);
}

void FormSession::noteRecord(detail::engine::Json const& record) {
    _recordTexts.clear();
    for (std::size_t index = 0; index < _fields.size(); ++index) {
        _recordTexts.push_back(recordText(record, index));
    }
}

void FormSession::refillFields(std::vector<std::size_t> const& indexes,
                               std::function<detail::engine::Json const*(std::size_t)> const& valueOf) {
    std::vector<std::size_t> loaded;
    runtime().batch([&] {
        _core->beginProgrammatic();
        for (std::size_t const index : indexes) {
            FieldState& field = *_fields.at(index);
            detail::engine::Json const* const incoming = valueOf(index);
            // An automatic form's saved field is a finished edit only while the record differs from what the
            // person typed: the record's form of the same value (`1.000` for `1`) is left out, so a refill
            // never rewrites text the person may still be typing.
            if (submitMode() == SubmitMode::Automatic && field.encodesLike(incoming)) {
                field.keepWire(incoming);
                continue;
            }
            field.load(incoming);
            loaded.push_back(index);
        }
        _core->markProgrammatic();
    });
    for (std::size_t const index : loaded) {
        noteLoaded(index);
    }
    // The round in flight was computed from what the fields held before: its replies load nothing, and one more round
    // follows it with what the refill left, as after a commit.
    if (!loaded.empty() && _round) {
        _round->stale = true;
        dropRoundsSent();
    }
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a path and a JSON value; swapped, the path is not found.
void FormSession::assign(std::string_view path, std::string_view jsonValue) {
    FieldState& target = field(path);
    auto const dom = detail::engine::parseJson(jsonValue);
    if (!dom) {
        return;
    }
    runtime().batch([&] {
        _core->beginProgrammatic();
        target.load(&*dom);
        _core->markProgrammatic();
    });
    countLoaded(path);
}

void FormSession::countLoaded(std::string_view path) {
    // A programmatic value is not an edit: the top-level field holding the target counts as loaded. A row is named by
    // position (`rows[0]`) or by key (`rows#3`), so all three separators end the field's name.
    for (std::size_t index = 0; index < _fields.size(); ++index) {
        std::string const& name = _fields.at(index)->spec().name;
        if (path.starts_with(name) && (path.size() == name.size() || path.at(name.size()) == '.' ||
                                       path.at(name.size()) == '[' || path.at(name.size()) == '#')) {
            noteLoaded(index);
        }
    }
}

void FormSession::clearField(std::string_view path) {
    FieldState& state = field(path);
    runtime().batch([&] {
        _core->beginProgrammatic();
        state.clear();
        _core->markProgrammatic();
    });
    countLoaded(path);
}

void FormSession::reset() {
    holdUnsent();
    runtime().batch([&] {
        for (auto const& field : _fields) {
            field->clear();
        }
        // Every field is blanked, so no edit is left to send.
        markSeen();
    });
    dropRoundsSent();
    markLoaded();
    newRecord();
}

std::size_t FormSession::addBeforeSubmit(std::function<void()> hook) {
    std::size_t const hookId = ++_nextHook;
    _beforeSubmit.emplace_back(hookId, std::move(hook));
    return hookId;
}

bool FormSession::modified(std::string_view path) const {
    FieldState const* state = nullptr;
    try {
        state = &field(path);
    } catch (std::out_of_range const&) {
        return false;
    }
    return modified(*state);
}

bool FormSession::rowModified(std::string_view arrayPath, std::uint64_t key) const {
    RowState const* const row = rowOf(arrayPath, key);
    if (row == nullptr) {
        return false;
    }
    static_cast<void>(_loadGeneration.get());
    if (addedSinceLoad(*row)) {
        return true;
    }
    return std::ranges::any_of(row->fields(), [this](auto const& member) { return modified(*member); });
}

std::optional<std::string> FormSession::refusal(std::string_view path) const {
    FieldState const* state = nullptr;
    try {
        state = &field(path);
    } catch (std::out_of_range const&) {
        return std::nullopt;
    }
    return refusalOf(*state);
}

std::optional<std::string> FormSession::refusalOf(FieldState const& state) const {
    auto const& held = _refusals.get();
    auto const found = held.find(state.path());
    if (found == held.end() || entryOf(state) != found->second.entry) {
        return std::nullopt;
    }
    return found->second.message;
}

std::string FormSession::entryOf(FieldState const& state) {
    FieldSpec const& spec = state.spec();
    if (spec.truncated || (spec.kind != FieldKind::Object && spec.kind != FieldKind::ObjectArray)) {
        return state.draft();
    }
    // An object and a list have no draft of their own: what they hold is their members', which the encoding follows.
    static_cast<void>(state.encoded().get());
    return state.snapshot();
}

// NOLINTNEXTLINE(misc-no-recursion): an Object's members and a row's are fields.
void FormSession::recordEntries(FieldState const& state, std::map<std::string, std::string, std::less<>>& out) {
    out.insert_or_assign(state.path(), entryOf(state));
    for (auto const& member : state.members()) {
        recordEntries(*member, out);
    }
    for (auto const& row : state.rows()) {
        for (auto const& member : row->fields()) {
            recordEntries(*member, out);
        }
    }
}

std::optional<std::string> FormSession::refusedBy(std::string const& reply) const {
    return runtime().untracked([&]() -> std::optional<std::string> {
        auto const errors = fieldErrorsOf(reply);
        return errors.empty() ? std::nullopt : std::optional{errors.begin()->second.message};
    });
}

void FormSession::revert(std::string_view path) {
    if (auto const hash = path.rfind('#');
        hash != std::string_view::npos && path.find('.', hash) == std::string_view::npos) {
        std::optional<std::size_t> const key = rowIndexOf(path.substr(hash + 1));
        RowState const* const row = key ? rowOf(path.substr(0, hash), *key) : nullptr;
        if (row == nullptr) {
            return;
        }
        FieldState& array = field(path.substr(0, hash));
        runtime().batch([&] {
            _core->beginProgrammatic();
            if (addedSinceLoad(*row)) {
                array.removeRow(row->key());
                // A collection loaded without engagement held no rows then, so once the last row added since is
                // reverted it is left out of the body again, as the record left it. A row removed by hand is an edit
                // and keeps it engaged.
                auto const loaded = _loadedCells.find(array.path());
                if (array.rows().empty() && (loaded == _loadedCells.end() || !loaded->second.engaged)) {
                    array.engaged().set(false);
                }
            } else {
                for (auto const& member : row->fields()) {
                    restoreLoaded(*member);
                }
            }
            _core->markProgrammatic();
        });
        return;
    }
    FieldState* state = nullptr;
    try {
        state = &field(path);
    } catch (std::out_of_range const&) {
        return;
    }
    runtime().batch([&] {
        _core->beginProgrammatic();
        restoreLoaded(*state);
        _core->markProgrammatic();
    });
}

void FormSession::dropRoundsSent() { _roundsFrom = _sequence + 1; }

void FormSession::deriveWith(DeriveOptions options) {
    _debounce.cancel();
    _derive = std::move(options);
}

void FormSession::noteCommit() {
    if (!_derive.evaluate && !_derive.derive) {
        return;
    }
    if (_round) {
        _round->stale = true;
        return;
    }
    if (_derive.scheduler == nullptr) {
        startRound();
        return;
    }
    _debounce = _derive.scheduler->after(_derive.debounce, _deriveScope.guard([this] { startRound(); }));
}

void FormSession::recalculate() {
    if (!_round && (_derive.evaluate || _derive.derive)) {
        _debounce.cancel();
        startRound();
    }
}

std::string FormSession::partialBody() const {
    return runtime().untracked([&] {
        std::string json = "{";
        bool first = true;
        for (auto const& field : _fields) {
            std::optional<std::string> literal = partialOf(*field);
            if (!literal) {
                continue;
            }
            json += (first ? "" : ",") + detail::engine::quote(field->spec().name) + ":" + *literal;
            first = false;
        }
        return json + "}";
    });
}

DeriveRound FormSession::captureRound() {
    DeriveRound round;
    round.sequence = ++_sequence;
    round.body = partialBody();
    runtime().untracked([&] {
        for (auto const& field : _fields) {
            collectRowKeys(*field, round.rowKeys);
        }
    });
    return round;
}

DeriveLoad FormSession::loadDerived(DeriveRound const& round, Derived const& reply) {
    DeriveLoad load;
    if (round.sequence < _derivedLoaded || round.sequence < _roundsFrom) {
        return load;
    }
    _derivedLoaded = round.sequence;
    std::vector<FieldState*> targets;
    std::vector<detail::engine::Json> values;
    for (Derived::Value const& value : reply.values) {
        Resolved const target = resolve(round, value.path);
        if (target.kind == Resolved::Kind::Dropped) {
            continue;
        }
        if (target.kind == Resolved::Kind::Missing || !target.field->spec().derived ||
            isComposite(target.field->spec())) {
            load.refused.push_back(value.path);
            continue;
        }
        auto dom = detail::engine::parseJson(value.value.str);
        if (!dom) {
            load.refused.push_back(value.path);
            continue;
        }
        targets.push_back(target.field);
        values.push_back(*std::move(dom));
    }
    writeKeepingLoaded(
        targets,
        [&] {
            for (std::size_t at = 0; at < targets.size(); ++at) {
                targets.at(at)->load(&values.at(at));
            }
        },
        false);
    noteLoads(targets.size());
    load.loaded = targets.size();
    return load;
}

DeriveLoad FormSession::loadDerived(DeriveRound const& round, std::string_view evaluatedBody) {
    DeriveLoad load;
    if (round.sequence < _evaluationLoaded || round.sequence < _roundsFrom) {
        return load;
    }
    auto const dom = detail::engine::parseJson(evaluatedBody);
    if (!dom || !dom->is_object()) {
        return load;
    }
    _evaluationLoaded = round.sequence;
    std::vector<std::pair<FieldState*, detail::engine::Json const*>> writes;
    runtime().untracked([&] {
        for (auto const& field : _fields) {
            collectComputed(round, *field, *dom, writes);
        }
    });
    std::vector<FieldState*> targets;
    targets.reserve(writes.size());
    for (auto const& write : writes) {
        targets.push_back(write.first);
    }
    writeKeepingLoaded(
        targets,
        [&] {
            for (auto const& [field, value] : writes) {
                field->load(value);
            }
        },
        false);
    noteLoads(writes.size());
    load.loaded = writes.size();
    return load;
}

void FormSession::switchUnitsAsLoaded(std::span<std::pair<FieldState*, std::size_t> const> switches) {
    if (switches.empty()) {
        return;
    }
    std::vector<FieldState*> targets;
    for (auto const& entry : switches) {
        targets.push_back(entry.first);
    }
    writeKeepingLoaded(targets, [&] {
        for (auto const& [field, index] : switches) {
            field->switchUnit(index);
        }
    });
}

void FormSession::showAtPlacesAsLoaded(std::span<std::pair<FieldState*, std::optional<std::uint32_t>> const> changes) {
    if (changes.empty()) {
        return;
    }
    std::vector<FieldState*> targets;
    for (auto const& entry : changes) {
        targets.push_back(entry.first);
    }
    writeKeepingLoaded(targets, [&] {
        for (auto const& [field, places] : changes) {
            field->showAtPlaces(places);
        }
    });
}

std::string FormSession::groupTitle(std::size_t group) const {
    FieldGroupSpec const& spec = detail::engine::elementAt(_core->model().groups(), group);
    if (spec.implicit) {
        return {};
    }
    _core->trackTexts();
    return render::resolveText(_core->options().translations, _core->options().bcp47, std::nullopt,
                               i18n::groupKey(_core->model().actionType(), group), spec.title);
}

void FormSession::rememberSent() {
    runtime().untracked([&] {
        if (_mutation.pending()) {
            return;
        }
        // A success the accept effect has not yet seen belongs to the snapshots about to be replaced, and so do the
        // field errors of a reply the refusal effect has not: they name rows by their place in what was sent.
        takeFieldErrors(_mutation.successCount(), _mutation.error());
        acceptSent();
        _sent.clear();
        _heldRefill.clear();
        for (auto const& field : _fields) {
            _sent.push_back(field->snapshot());
        }
        _sentCells.clear();
        for (auto const& field : _fields) {
            recordCells(*field, _sentCells);
        }
        _sentEntries.clear();
        for (auto const& field : _fields) {
            recordEntries(*field, _sentEntries);
        }
        _sentRows.rowKeys.clear();
        for (auto const& field : _fields) {
            collectRowKeys(*field, _sentRows.rowKeys);
        }
    });
}

std::vector<std::string> FormSession::snapshots() const {
    std::vector<std::string> out;
    out.reserve(_fields.size());
    for (auto const& field : _fields) {
        out.push_back(field->snapshot());
    }
    return out;
}

void FormSession::markSeen() {
    _lastSubmitted = _body.peek();
    _seenSnapshots = snapshots();
}

bool FormSession::endsEditOnSave(FieldState const& field) const {
    if (_core->model().submitMode() == SubmitMode::Explicit) {
        return true;
    }
    FieldSpec const& spec = field.spec();
    return !spec.truncated && spec.kind != FieldKind::Object && spec.kind != FieldKind::ObjectArray;
}

void FormSession::acceptSent() {
    std::uint64_t const successes = _mutation.successCount();
    if (successes == _acceptedSuccesses) {
        return;
    }
    _acceptedSuccesses = successes;
    // A reply that names field errors did not save the record: what was sent stays an edit. A reply about a record
    // loaded before the one held saved nothing of it, even where a field holds the value that was sent.
    std::map<std::size_t, std::optional<detail::engine::Json>> const held = std::exchange(_heldRefill, {});
    if (std::optional<std::string> const& reply = _mutation.lastResult();
        _outcomeRecord.peek() != _record.peek() || (reply.has_value() && !saves(*reply))) {
        _sent.clear();
        return;
    }
    std::vector<std::size_t> follow;
    for (std::size_t index = 0; index < _sent.size(); ++index) {
        FieldState const& field = *_fields.at(index);
        if (!endsEditOnSave(field)) {
            continue;
        }
        // The record holds what was sent, for a field changed since too: what it shows now is an edit of that, the
        // value it was loaded with included.
        _loaded.at(index) = _sent.at(index);
        replaceLoaded(field, _sentCells);
        _fields.at(index)->forgetWire();
        if (field.snapshot() == _sent.at(index) && held.contains(index)) {
            follow.push_back(index);
        }
    }
    _sent.clear();
    if (!follow.empty()) {
        refillFields(follow, [&held](std::size_t index) {
            std::optional<detail::engine::Json> const& value = held.at(index);
            return value ? &*value : nullptr;
        });
    }
}

bool FormSession::edited() {
    return runtime().untracked([&] {
        // A success the accept effect has not yet seen is what the fields are compared with.
        acceptSent();
        for (std::size_t index = 0; index < _fields.size(); ++index) {
            if (_fields.at(index)->snapshot() != _loaded.at(index)) {
                return true;
            }
        }
        return false;
    });
}

void FormSession::markLoaded() {
    _loaded.clear();
    _recordTexts.resize(_fields.size());
    for (auto const& field : _fields) {
        _loaded.push_back(field->snapshot());
    }
    _loadedCells.clear();
    for (auto const& field : _fields) {
        recordCells(*field, _loadedCells);
    }
    _loadGeneration.set(_loadGeneration.peek() + 1);
    _loads.set(_loads.peek() + 1);
}

std::map<std::string, FormSession::Refused, std::less<>> FormSession::fieldErrorsOf(
    std::optional<std::string> const& reply) const {
    std::map<std::string, Refused, std::less<>> out;
    auto const dom = reply ? detail::engine::parseJson(*reply) : std::nullopt;
    detail::engine::Json const* const errors = dom ? detail::engine::member(*dom, "errors") : nullptr;
    if (errors == nullptr || !errors->is_object()) {
        return out;
    }
    for (auto const& [path, entry] : errors->get_object()) {
        // An empty list says nothing about the field; an empty text still refuses it.
        std::optional<std::string> given;
        if (entry.is_string()) {
            given = entry.get_string();
        } else if (entry.is_array() && !entry.get_array().empty() && entry.get_array().front().is_string()) {
            given = entry.get_array().front().get_string();
        }
        if (!given) {
            continue;
        }
        std::string message = given->empty() ? fieldError("refused", _core->values()).message : *std::move(given);
        // What the field held when it was sent, which is what the message is about.
        auto const entryAtSend = [this](FieldState const& state) {
            auto const sent = _sentEntries.find(state.path());
            return sent == _sentEntries.end() ? entryOf(state) : sent->second;
        };
        if (path.contains('[')) {
            // A row is named by its place in the body sent: resolve it through the keys the rows had then.
            Resolved const sent = resolve(_sentRows, path);
            if (sent.kind == Resolved::Kind::Found) {
                out.insert_or_assign(sent.field->path(),
                                     Refused{.message = std::move(message), .entry = entryAtSend(*sent.field)});
            } else if (sent.kind == Resolved::Kind::Dropped) {
                out.insert_or_assign(path, Refused{.message = std::move(message), .entry = {}});
            }
            continue;
        }
        try {
            FieldState const& state = field(path);
            out.insert_or_assign(state.path(), Refused{.message = std::move(message), .entry = entryAtSend(state)});
        } catch (std::out_of_range const&) {  // NOLINT(bugprone-empty-catch)
            // A path the form has no field for is not shown at any field.
        }
    }
    return out;
}

void FormSession::takeFieldErrors(std::uint64_t successes, std::exception_ptr const& error) {
    if (successes == _errorsSeenSuccesses && error == _refusalSeen) {
        return;
    }
    bool const succeeded = successes != _errorsSeenSuccesses;
    _errorsSeenSuccesses = successes;
    _refusalSeen = error;
    bool const current = _outcomeRecord.peek() == _record.peek();
    _refusals.set(succeeded && current ? fieldErrorsOf(_mutation.lastResult())
                                       : std::map<std::string, Refused, std::less<>>{});
}

// NOLINTNEXTLINE(misc-no-recursion): an Object's members and a row's are fields.
void FormSession::recordCells(FieldState const& state, LoadedCells& cells) const {
    FieldSpec const& spec = state.spec();
    if (spec.truncated) {
        return;
    }
    // NOLINTNEXTLINE(misc-no-recursion): an Object's members and a row's are fields, which the walk visits in turn.
    runtime().untracked([&] {
        if (spec.kind == FieldKind::Object) {
            for (auto const& member : state.members()) {
                recordCells(*member, cells);
            }
        } else if (spec.kind == FieldKind::ObjectArray) {
            cells.insert_or_assign(state.path(), LoadedCell{.engaged = state.engaged().get()});
            for (auto const& row : state.rows()) {
                cells.insert_or_assign(state.path() + "#" + std::to_string(row->key()), LoadedCell{});
                for (auto const& member : row->fields()) {
                    recordCells(*member, cells);
                }
            }
        } else {
            cells.insert_or_assign(
                state.path(),
                LoadedCell{.text = state.draft(), .unit = state.unit().get(), .engaged = state.engaged().get()});
        }
    });
}

void FormSession::noteLoads(std::size_t written) {
    if (written > 0) {
        _loads.set(_loads.peek() + 1);
    }
}

void FormSession::noteLoaded(std::size_t index) {
    FieldState const& state = *_fields.at(index);
    _loaded.at(index) = state.snapshot();
    LoadedCells now;
    recordCells(state, now);
    if (index < _sent.size()) {
        // Loaded while a submission is out: the record holds this of the field, and not what was sent.
        _sent.at(index) = _loaded.at(index);
        replaceCells(state, now, _sentCells);
    }
    replaceLoaded(state, now);
}

void FormSession::replaceCells(FieldState const& state, LoadedCells const& cells, LoadedCells& held) {
    std::string const& name = state.path();
    auto const within = [&name](auto const& entry) {
        std::string const& path = entry.first;
        return path == name || (path.size() > name.size() && path.starts_with(name) &&
                                (path.at(name.size()) == '.' || path.at(name.size()) == '#'));
    };
    std::erase_if(held, within);
    std::ranges::copy_if(cells, std::inserter(held, held.end()), within);
}

void FormSession::replaceLoaded(FieldState const& state, LoadedCells const& cells) {
    replaceCells(state, cells, _loadedCells);
    _loadGeneration.set(_loadGeneration.peek() + 1);
    _loads.set(_loads.peek() + 1);
}

// NOLINTNEXTLINE(misc-no-recursion): an Object's members are fields.
bool FormSession::modified(FieldState const& state) const {
    FieldSpec const& spec = state.spec();
    if (spec.truncated || spec.kind == FieldKind::Object || spec.kind == FieldKind::ObjectArray || spec.computed ||
        spec.derived) {
        return false;
    }
    static_cast<void>(_loadGeneration.get());
    auto const found = _loadedCells.find(state.path());
    // A member of a row added since the load.
    if (found == _loadedCells.end()) {
        return true;
    }
    return state.draft() != found->second.text || state.unit().get() != found->second.unit;
}

RowState const* FormSession::rowOf(std::string_view arrayPath, std::uint64_t key) const {
    FieldState const* array = nullptr;
    try {
        array = &field(arrayPath);
    } catch (std::out_of_range const&) {
        return nullptr;
    }
    if (array->spec().kind != FieldKind::ObjectArray) {
        return nullptr;
    }
    auto const& rows = array->rows();
    auto const found = std::ranges::find(rows, key, &RowState::key);
    return found == rows.end() ? nullptr : found->get();
}

bool FormSession::addedSinceLoad(RowState const& row) const {
    std::string const& first = row.fields().empty() ? std::string{} : row.fields().front()->path();
    // A member's path is `<array>#<key>.<member>`: the row's own entry is the part before the member.
    std::string const rowPath = first.substr(0, first.rfind('.'));
    return !_loadedCells.contains(rowPath);
}

// NOLINTNEXTLINE(misc-no-recursion): an Object's members are fields.
void FormSession::restoreLoaded(FieldState& state) {
    FieldSpec const& spec = state.spec();
    if (spec.truncated || spec.kind == FieldKind::ObjectArray) {
        return;
    }
    if (spec.kind == FieldKind::Object) {
        for (auto const& member : state.members()) {
            restoreLoaded(*member);
        }
        return;
    }
    auto const found = _loadedCells.find(state.path());
    bool const loaded = found != _loadedCells.end();
    state.text().set(loaded ? found->second.text : std::string{});
    state.unit().set(loaded ? found->second.unit : spec.entryUnit);
    state.engaged().set(loaded && found->second.engaged);
}

std::optional<std::string> FormSession::assemble() const {
    std::string json = "{";
    bool first = true;
    for (auto const& field : _fields) {
        Encoding const& encoding = field->encoded().get();
        bool const required = field->required().get();
        std::string literal;
        if (!encoding.has_value()) {
            if (field->sendsCleared()) {
                literal = "null";
            } else if (required) {
                return std::nullopt;
            } else {
                continue;
            }
        } else if (!encoding->has_value()) {
            return std::nullopt;
        } else {
            literal = (*encoding)->json;
        }
        json += (first ? "" : ",") + detail::engine::quote(field->spec().name) + ":" + literal;
        first = false;
    }
    if (gatingVerdict(_core->model().rules(), _core->lookup()) == Tri::False) {
        return std::nullopt;
    }
    return json + "}";
}

void FormSession::autoSubmit() {
    if (_core->model().submitMode() != SubmitMode::Automatic || _core->held()) {
        return;
    }
    // While a Choice's options are in flight its selection is unjudged: a parent just changed, and the selection
    // may be one the new options no longer back. Waiting lets the stale selection be cleared first; the settled
    // query wakes this Effect again.
    bool const unjudged = std::ranges::any_of(_fields, [](auto const& field) { return field->optionsPending(); });
    // The submission is Exclusive: while one is in flight a new run would be refused and its body lost. Waiting
    // here sends the latest body once the one in flight settles, which wakes this Effect again.
    bool const waits = _mutation.pending() || unjudged;
    static_cast<void>(_heldEditsVersion.get());
    std::optional<std::string> const& body = _body.get();
    bool const unsent = body.has_value() && body != _lastSubmitted;
    if (unsent && (waits || _waiting)) {
        runtime().untracked([&] {
            if (snapshots() != _seenSnapshots) {
                noteWaiting(*body);
            }
        });
    }
    if (waits) {
        return;
    }
    if (!_heldEdits.empty()) {
        runtime().untracked([&] { sendHeld(); });
        return;
    }
    std::optional<Waiting> waiting = std::exchange(_waiting, std::nullopt);
    if (!unsent) {
        return;
    }
    if (waiting && waiting->body == *body && _core->options().target) {
        _via = std::move(waiting);
    }
    _lastSubmitted = body;
    _seenSnapshots = snapshots();
    rememberSent();
    std::string const toSend = *body;
    _runBody = toSend;
    runtime().untracked([&] {
        if (_mutation.run(toSend)) {
            _attempts.set(_attempts.peek() + 1);
        }
        _via.reset();
    });
}

void FormSession::noteWaiting(std::string const& body) {
    if (_waiting && _waiting->body == body) {
        return;
    }
    auto const& target = _core->options().target;
    Waiting next{.target = target ? target() : SubmitTarget{.id = {}, .submit = _submit},
                 .body = body,
                 .record = _record.peek()};
    if (_waiting && _waiting->target.id != next.target.id) {
        _heldEdits.push_back(*std::move(_waiting));
    }
    _waiting = std::move(next);
}

void FormSession::holdUnsent() {
    if (_core->model().submitMode() != SubmitMode::Automatic) {
        return;
    }
    runtime().untracked([&] {
        std::optional<std::string> const& body = _body.peek();
        if (body.has_value() && body != _lastSubmitted && snapshots() != _seenSnapshots) {
            noteWaiting(*body);
        }
    });
    if (std::optional<Waiting> waiting = std::exchange(_waiting, std::nullopt)) {
        _heldEdits.push_back(*std::move(waiting));
        _heldEditsVersion.set(_heldEditsVersion.peek() + 1);
    }
}

void FormSession::reloadOptions() {
    runtime().batch([&] {
        for (auto const& field : _fields) {
            field->reloadOptions();
        }
    });
}

void FormSession::sendHeld() {
    Waiting held = std::move(_heldEdits.front());
    _heldEdits.pop_front();
    // What is sent belongs to a record no longer shown: its success ends no edit of the one that is.
    _sent.clear();
    _heldRefill.clear();
    _runBody = held.body;
    std::string const body = held.body;
    _via = std::move(held);
    if (_mutation.run(body)) {
        _attempts.set(_attempts.peek() + 1);
    }
    _via.reset();
}

// NOLINTNEXTLINE(misc-no-recursion): an Object's members and a row's are fields.
std::optional<std::string> FormSession::partialOf(FieldState const& field) {
    FieldSpec const& spec = field.spec();
    // NOLINTNEXTLINE(misc-no-recursion): an Object's members and a row's are fields, which the walk visits in turn.
    auto const membersOf = [](std::span<std::unique_ptr<FieldState> const> members) {
        std::string json = "{";
        bool first = true;
        for (auto const& member : members) {
            if (std::optional<std::string> literal = partialOf(*member)) {
                json += (first ? "" : ",") + detail::engine::quote(member->spec().name) + ":" + *literal;
                first = false;
            }
        }
        return json + "}";
    };
    if (!spec.truncated && spec.kind == FieldKind::Object) {
        std::string json = membersOf(field.members());
        return json == "{}" ? std::nullopt : std::optional{json};
    }
    if (!spec.truncated && spec.kind == FieldKind::ObjectArray && !field.rows().empty()) {
        std::string json = "[";
        bool first = true;
        for (auto const& row : field.rows()) {
            json += (first ? "" : ",") + membersOf(row->fields());
            first = false;
        }
        return json + "]";
    }
    Encoding const& encoding = field.encoded().get();
    if (encoding.has_value() && encoding->has_value()) {
        return (*encoding)->json;
    }
    if (!encoding.has_value() && spec.blankAs == BlankAs::Empty && field.engaged().get()) {
        return std::string{"null"};
    }
    return std::nullopt;
}

// NOLINTNEXTLINE(misc-no-recursion): an Object's members and a row's are fields.
void FormSession::collectRowKeys(FieldState const& field,
                                 std::map<std::string, std::vector<std::uint64_t>, std::less<>>& out) {
    FieldSpec const& spec = field.spec();
    if (spec.truncated) {
        return;
    }
    if (spec.kind == FieldKind::Object) {
        for (auto const& member : field.members()) {
            collectRowKeys(*member, out);
        }
    } else if (spec.kind == FieldKind::ObjectArray) {
        std::vector<std::uint64_t>& keys = out[field.path()];
        for (auto const& row : field.rows()) {
            keys.push_back(row->key());
            for (auto const& member : row->fields()) {
                collectRowKeys(*member, out);
            }
        }
    }
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): one case per segment's form.
FormSession::Resolved FormSession::resolve(DeriveRound const& round, std::string_view path) const {
    // NOLINTNEXTLINE(readability-function-cognitive-complexity): one sequential pass whose steps share its running state; splitting it would thread that state through parameters.
    return runtime().untracked([&] {
        std::span<std::unique_ptr<FieldState> const> scope = _fields;
        FieldState* current = nullptr;
        std::string_view rest = path;
        while (!rest.empty()) {
            auto const dot = rest.find('.');
            std::string_view segment = rest.substr(0, dot);
            rest = dot == std::string_view::npos ? std::string_view{} : rest.substr(dot + 1);
            std::optional<std::size_t> index;
            if (auto const bracket = segment.find('['); bracket != std::string_view::npos) {
                if (!segment.ends_with(']')) {
                    return Resolved{};
                }
                index = rowIndexOf(segment.substr(bracket + 1, segment.size() - bracket - 2));
                if (!index) {
                    return Resolved{};
                }
                segment = segment.substr(0, bracket);
            }
            auto const found =
                std::ranges::find_if(scope, [&](auto const& entry) { return entry->spec().name == segment; });
            if (found == scope.end()) {
                return Resolved{};
            }
            current = found->get();
            if (index) {
                if (current->spec().kind != FieldKind::ObjectArray || rest.empty()) {
                    return Resolved{};
                }
                auto const sent = round.rowKeys.find(current->path());
                if (sent == round.rowKeys.end() || *index >= sent->second.size()) {
                    return Resolved{};
                }
                auto const& rows = current->rows();
                auto const row = std::ranges::find(rows, sent->second.at(*index), &RowState::key);
                if (row == rows.end()) {
                    return Resolved{.kind = Resolved::Kind::Dropped, .field = nullptr};
                }
                scope = (*row)->fields();
            } else {
                scope = current->members();
                if (!rest.empty() && scope.empty()) {
                    return Resolved{};
                }
            }
        }
        return current == nullptr ? Resolved{} : Resolved{.kind = Resolved::Kind::Found, .field = current};
    });
}

// NOLINTNEXTLINE(misc-no-recursion): an Object's members and a row's are fields.
void FormSession::collectComputed(DeriveRound const& round, FieldState& field, detail::engine::Json const& object,
                                  std::vector<std::pair<FieldState*, detail::engine::Json const*>>& out) {
    FieldSpec const& spec = field.spec();
    if (spec.truncated) {
        return;
    }
    detail::engine::Json const* const value = detail::engine::member(object, spec.name);
    if (spec.kind == FieldKind::Object) {
        if (value != nullptr && value->is_object()) {
            for (auto const& member : field.members()) {
                collectComputed(round, *member, *value, out);
            }
        }
        return;
    }
    if (spec.kind == FieldKind::ObjectArray) {
        auto const sent = round.rowKeys.find(field.path());
        if (value == nullptr || !value->is_array() || sent == round.rowKeys.end()) {
            return;
        }
        auto const& elements = value->get_array();
        auto const& rows = field.rows();
        for (std::size_t at = 0; at < elements.size() && at < sent->second.size(); ++at) {
            auto const row = std::ranges::find(rows, sent->second.at(at), &RowState::key);
            if (row != rows.end() && elements.at(at).is_object()) {
                for (auto const& member : (*row)->fields()) {
                    collectComputed(round, *member, elements.at(at), out);
                }
            }
        }
        return;
    }
    if (spec.computed) {
        out.emplace_back(&field, value);
    }
}

bool FormSession::holdsLoaded(FieldState const& field) const {
    auto const found = _loadedCells.find(field.path());
    return found != _loadedCells.end() && field.draft() == found->second.text &&
           field.unit().peek() == found->second.unit;
}

// NOLINTNEXTLINE(misc-no-recursion): a stale round's settling starts the next round, which settles through its replies in turn.
void FormSession::startRound() {
    _debounce.cancel();
    _round = InFlight{.round = captureRound()};
    _round->evaluated = !_derive.evaluate;
    _round->derived = !_derive.derive;
    _deriveState.set(DeriveState::Running);
    std::uint64_t const sequence = _round->round.sequence;
    std::string const body = _round->round.body;
    if (_derive.evaluate) {
        // Through `callHost`: a host call that throws or returns an empty Completion settles the round as failed
        // instead of leaving it running, which would hold off every later round.
        async::callHost(runtime().owner(), [&] { return _derive.evaluate(body); })
            .then(_deriveScope.token(),
                  [this, sequence](std::string const& reply) {
                      if (_round && _round->round.sequence == sequence) {
                          static_cast<void>(loadDerived(_round->round, std::string_view{reply}));
                      }
                      settled(sequence, true, false);
                  })
            .onError(_deriveScope.token(),
                     [this, sequence](std::exception_ptr const&) { settled(sequence, true, true); });
    }
    if (_derive.derive) {
        async::callHost(runtime().owner(), [&] { return _derive.derive(R"({"body":)" + body + "}"); })
            .then(_deriveScope.token(),
                  [this, sequence](std::string const& reply) {
                      bool failed = false;
                      std::vector<std::string> refused;
                      if (_round && _round->round.sequence == sequence) {
                          Derived values;
                          if (auto const error = glz::read<glz::opts{.error_on_unknown_keys = false}>(values, reply)) {
                              failed = true;
                          } else {
                              refused = loadDerived(_round->round, values).refused;
                          }
                      }
                      // Settled before the host hears of what was refused, so its callback cannot leave the round
                      // running by throwing.
                      settled(sequence, false, failed);
                      if (!refused.empty() && _derive.refused) {
                          _derive.refused(refused);
                      }
                  })
            .onError(_deriveScope.token(),
                     [this, sequence](std::exception_ptr const&) { settled(sequence, false, true); });
    }
    if (_round->evaluated && _round->derived) {
        settled(sequence, true, false);
    }
}

// NOLINTNEXTLINE(misc-no-recursion): a stale round's settling starts the next round, which settles through its replies in turn.
void FormSession::settled(std::uint64_t sequence, bool evaluation, bool failed) {
    if (!_round || _round->round.sequence != sequence) {
        return;
    }
    (evaluation ? _round->evaluated : _round->derived) = true;
    _round->failed = _round->failed || failed;
    if (!_round->evaluated || !_round->derived) {
        return;
    }
    bool const stale = _round->stale;
    bool const anyFailed = _round->failed;
    _round.reset();
    _deriveState.set(anyFailed ? DeriveState::Failed : DeriveState::Current);
    _deriveFailing.set(anyFailed);
    if (stale) {
        startRound();
    }
}

}  // namespace morph::forms
