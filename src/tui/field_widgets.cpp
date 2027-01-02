// SPDX-License-Identifier: Apache-2.0

#include "tui/field_widgets.hpp"

#include <libunicode/convert.h>

#include <algorithm>
#include <chrono>
#include <core/tui/Buffer.hpp>
#include <core/tui/Modifier.hpp>
#include <core/tui/Theme.hpp>
#include <cstdlib>
#include <format>
#include <memory>
#include <morph/ui/date_pattern.hpp>
#include <morph/ui/hex_color.hpp>
#include <morph/ui/text_cursor.hpp>
#include <morph/ui/theme.hpp>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "tui/context.hpp"
#include "tui/drag.hpp"

namespace morph::tui::detail {

using ::core::tui::EventResult;
using ::core::tui::KeyCode;

namespace {

constexpr std::chrono::minutes kDay{24 * 60};

bool isPlain(::core::tui::KeyEvent const& key) noexcept {
    return ::core::tui::withoutLockKeys(key.modifiers) == ::core::tui::Modifier::None;
}

/// Whether InputField would drop @p codepoint typed as a key: it takes a character only below U+10000, where
/// core::tui's special keys start, and outside the private-use area, which the kitty keyboard protocol uses for keys.
constexpr bool isDroppedCharacter(char32_t codepoint) noexcept {
    return codepoint >= 0x10000 || (codepoint >= 0xE000 && codepoint <= 0xF8FF);
}

/// @p event as the field should see it: a character InputField would drop (most emoji, private-use characters) goes
/// in as a one-character paste. A typed character has its codepoint as its KeyCode, which can equal a special key's
/// (U+10001 is Tab's), so this comes before anything looks at the KeyCode.
::core::tui::InputEvent asFieldInput(::core::tui::InputEvent const& event) {
    // A terminal commonly sends a line break inside a paste as CR: as CR LF or a lone CR it is one line feed, which a
    // multi-line field keeps and a single-line field turns into a space.
    if (auto const* const paste = std::get_if<::core::tui::PasteEvent>(&event);
        paste != nullptr && paste->text.contains('\r')) {
        std::string text;
        text.reserve(paste->text.size());
        for (std::size_t at = 0; at < paste->text.size(); ++at) {
            char const character = paste->text.at(at);
            if (character != '\r') {
                text.push_back(character);
            } else if (at + 1 == paste->text.size() || paste->text.at(at + 1) != '\n') {
                text.push_back('\n');
            }
        }
        return ::core::tui::PasteEvent{.text = std::move(text)};
    }
    auto const* const key = std::get_if<::core::tui::KeyEvent>(&event);
    if (key == nullptr || !isDroppedCharacter(key->codepoint) || static_cast<char32_t>(key->key) != key->codepoint) {
        return event;
    }
    auto const modifiers = ::core::tui::withoutLockKeys(key->modifiers);
    if (modifiers != ::core::tui::Modifier::None && modifiers != ::core::tui::Modifier::Shift) {
        return event;
    }
    return ::core::tui::PasteEvent{.text = unicode::convert_to<char>(std::u32string_view{&key->codepoint, 1})};
}

/// Whether @p key is one of the workspace shell's chords that a text field would take for editing.
[[nodiscard]] bool isShellChord(::core::tui::KeyEvent const& key) {
    return matchesChord("Ctrl+W", key) || matchesChord("Ctrl+K", key);
}

/// Whether @p key moves by a line: core::tui recalls a command history with it in a field of one line, and a field
/// here has none, so such a field leaves the key to what is around it.
[[nodiscard]] bool movesByLine(::core::tui::KeyEvent const& key) {
    return key.key == KeyCode::Up || key.key == KeyCode::Down || matchesChord("Ctrl+P", key) ||
           matchesChord("Ctrl+N", key);
}

/// The view of a field widget (see `makeFieldView`).
class FieldView final : public Hosted<::core::tui::InputField> {
public:
    FieldView(WidgetBase& owner, FieldOwner& fields) : Hosted{owner}, _fields{&fields} {}

    /// A field view has no children, so unlike a root View it has no drawn bounds below it to forget.
    void render(::core::tui::Canvas& canvas) override { owner().render(canvas); }

    /// An edit, Enter or an intercepted key may end in a handler that destroys the owner and this view with it, so
    /// nothing is touched after those calls.
    [[nodiscard]] EventResult onEvent(::core::tui::InputEvent const& event) override {
        if (escapeEndsDrag(owner().context(), event)) {
            return EventResult::Handled;
        }
        if (auto const* mouse = std::get_if<::core::tui::MouseEvent>(&event)) {
            return owner().pointer(*mouse);
        }
        owner().context().userActs();
        if (!owner().actionable() || owner().blockedByDialog()) {
            return EventResult::Ignored;
        }
        auto const input = asFieldInput(event);
        EventResult const own = ownInput(input);
        auto const* const key = std::get_if<::core::tui::KeyEvent>(&input);
        // What the field leaves goes to an open spotlight that rings it, as for any widget (`WidgetBase::dispatch`).
        return key == nullptr || own != EventResult::Ignored || isActivation(*key) ? own : owner().targetChord(*key);
    }

    void onFocus() override {
        if (owner().context().givenUp == this) {
            owner().context().userActs();
        }
    }

    /// Completes what was typed, unless the owner is being destroyed (it unregisters this view before clearing the
    /// focus) or the user cannot reach it. The owner's handler may destroy it, so nothing is touched afterwards.
    void onBlur() override {
        if (owner().context().ownerOf(this) != &owner() || owner().context().givenUp == this ||
            !owner().actionable() || owner().readOnly()) {
            return;
        }
        _fields->left();
    }

private:
    /// What the field itself does with @p input: its chords first, then its editing keys. The owner is alive after
    /// `Ignored`.
    [[nodiscard]] EventResult ownInput(::core::tui::InputEvent const& input) {
        auto* const fields = _fields;
        if (auto const* key = std::get_if<::core::tui::KeyEvent>(&input)) {
            // The field's own chords come before its editing keys, so a chord it declares takes that key from it.
            if (EventResult const result = owner().chord(*key); result != EventResult::Ignored) {
                return result;
            }
            // The shell's chords that core::tui also edits text with: Ctrl+W deletes a word and Ctrl+K to the end.
            if (isShellChord(*key)) {
                if (EventResult const result = owner().outerChord(*key); result != EventResult::Ignored) {
                    return result;
                }
            }
            if (key->codepoint == 0 && (key->key == KeyCode::Tab || key->key == KeyCode::Escape)) {
                return EventResult::Ignored;
            }
            if (!owner().readOnly()) {
                if (auto const handled = fields->intercept(*key)) {
                    return *handled;
                }
            }
            if (movesByLine(*key) && !isMultiline()) {
                return EventResult::Ignored;
            }
            if (owner().readOnly()) {
                return lockedEvent(input);
            }
        } else if (owner().readOnly()) {
            return lockedEvent(input);
        }
        auto const action = processEvent(input);
        if (action == ::core::tui::InputFieldAction::Changed) {
            owner().refresh();
            fields->edited();
            return EventResult::Handled;
        }
        if (action == ::core::tui::InputFieldAction::Submit) {
            return submit(*fields);
        }
        // None, and the agent-shell actions (Ctrl+T, Ctrl+G, …) that mean nothing here, bubble on: the widget's
        // chords were tried first.
        return EventResult::Ignored;
    }

    /// Enter: the field submits, and the key stops here when the owner submits; otherwise the field has committed
    /// and Enter goes on outwards, to a dialog's default. The commit's handler may destroy the owner and this view,
    /// and then the key stops here too, since nothing may bubble from a destroyed view.
    [[nodiscard]] EventResult submit(FieldOwner& fields) {
        if (fields.submits()) {
            fields.submitted();
            return EventResult::Handled;
        }
        Context& context = owner().context();
        WidgetBase* alive = &owner();
        context.watches.push_back(&alive);
        fields.submitted();
        std::erase(context.watches, &alive);
        return alive != nullptr ? EventResult::Ignored : EventResult::Handled;
    }

    /// What a read-only field does with @p input: whatever moves the cursor or the selection does so, and whatever
    /// would change the text is undone and reports nothing, nor does a submit.
    [[nodiscard]] EventResult lockedEvent(::core::tui::InputEvent const& input) {
        std::string const before{text()};
        auto const cursorBefore = cursor();
        auto const action = processEvent(input);
        if (text() != before) {
            setText(before);
            setCursor(cursorBefore);
        }
        if (action == ::core::tui::InputFieldAction::Changed) {
            owner().refresh();
            return EventResult::Handled;
        }
        if (action == ::core::tui::InputFieldAction::Submit) {
            return _fields->submits() ? EventResult::Handled : EventResult::Ignored;
        }
        return EventResult::Ignored;
    }

    FieldOwner* _fields;
};

}  // namespace

std::unique_ptr<::core::tui::InputField> makeFieldView(WidgetBase& owner, FieldOwner& fields) {
    return std::make_unique<FieldView>(owner, fields);
}

void paintField(::core::tui::InputField& field, FieldOwner const& fields, bool reachable, ::core::tui::Canvas& canvas,
                bool strong) {
    auto const& theme = canvas.theme();
    auto& buffer = canvas.buffer();
    auto const cursor = buffer.cursor();
    bool const cursorShown = buffer.cursorVisible();
    ::core::tui::InputFieldStyles styles{};
    if (!reachable) {
        styles.text = theme.textMuted;
    } else if (strong) {
        ::core::tui::Style text = field.focused() ? theme.inputFocused : theme.inputNormal;
        text.bold = true;
        styles.text = text;
    }
    field.setStyles(styles);
    field.InputField::render(canvas);
    if (!field.focused()) {
        buffer.setCursor(cursor.y, cursor.x);
        buffer.setCursorVisible(cursorShown);
    }
    if (field.text().empty() && !fields.placeholder().empty()) {
        canvas.putString(0, displayWidth(field.prompt()), fields.placeholder(), theme.inputPlaceholder);
    }
    if (fields.invalid() && canvas.width() > 0) {
        canvas.put(0, canvas.width() - 1, "!", theme.error);
    }
}

void paintElidedField(::core::tui::InputField& field, FieldOwner const& fields, bool reachable,
                      ::core::tui::Canvas& canvas, bool strong, bool elidable, int reserved) {
    int const room = canvas.width() - reserved - (fields.invalid() ? 1 : 0);
    if (!elidable || field.focused() || displayWidth(field.text()) <= room) {
        paintField(field, fields, reachable, canvas, strong);
        return;
    }
    auto const& theme = canvas.theme();
    ::core::tui::Style text = reachable ? theme.inputNormal : theme.textMuted;
    text.bold = text.bold || (reachable && strong);
    canvas.putString(0, 0, elidedLine(field.text(), room), text);
    if (fields.invalid() && canvas.width() > 0) {
        canvas.put(0, canvas.width() - 1, "!", theme.error);
    }
}

namespace {

/// The largest year a calendar date holds; the smallest is its negative.
constexpr int kLastYear = static_cast<int>(std::chrono::year::max());

}  // namespace

// Split in milliseconds: a count of days or minutes may have 32 bits, which minutes since 1970 outgrow in year 6053
// and days in far later ones.
std::string formatLocal(morph::time::DateTime instant, ui::DateMode mode, int offsetMinutes) {
    using Instant = std::chrono::sys_time<std::chrono::milliseconds>;
    auto const local = instant.value + std::chrono::minutes{offsetMinutes};
    if (local < Instant{std::chrono::sys_days{std::chrono::year{-kLastYear} / 1 / 1}} ||
        local >= Instant{std::chrono::sys_days{std::chrono::year{kLastYear} / 12 / 31} + std::chrono::days{1}}) {
        return {};
    }
    auto const days = std::chrono::floor<std::chrono::days>(local);
    std::chrono::year_month_day const date{days};
    int const year = static_cast<int>(date.year());
    auto text = std::format("{}{:04}-{:02}-{:02}", year < 0 ? "-" : "", std::abs(year),
                            static_cast<unsigned>(date.month()), static_cast<unsigned>(date.day()));
    if (mode == ui::DateMode::DateTime) {
        std::chrono::hh_mm_ss const clock{std::chrono::floor<std::chrono::minutes>(local - days)};
        text += std::format(" {:02}:{:02}", clock.hours().count(), clock.minutes().count());
    }
    return text;
}

namespace {

/// @p text as a number, when it is one to nine ASCII digits.
std::optional<int> digitsValue(std::string_view text) {
    if (text.empty() || text.size() > 9) {
        return std::nullopt;
    }
    int value = 0;
    for (char const digit : text) {
        if (digit < '0' || digit > '9') {
            return std::nullopt;
        }
        value = (value * 10) + (digit - '0');
    }
    return value;
}

/// The day @p text names as `formatLocal` writes it: at least four year digits, `-` before a year below zero, then
/// `-MM-DD`; a date the calendar does not have, or a year past the ones it holds, is none.
std::optional<std::chrono::sys_days> parseDay(std::string_view text) {
    if (text.size() < 10 || text.at(text.size() - 3) != '-' || text.at(text.size() - 6) != '-') {
        return std::nullopt;
    }
    auto yearText = text.substr(0, text.size() - 6);
    bool const negative = yearText.starts_with('-');
    if (negative) {
        yearText.remove_prefix(1);
    }
    auto const year = yearText.size() >= 4 ? digitsValue(yearText) : std::nullopt;
    auto const month = digitsValue(text.substr(text.size() - 5, 2));
    auto const day = digitsValue(text.substr(text.size() - 2));
    if (!year || *year > kLastYear || !month || !day) {
        return std::nullopt;
    }
    std::chrono::year_month_day const date{std::chrono::year{negative ? -*year : *year},
                                           std::chrono::month{static_cast<unsigned>(*month)},
                                           std::chrono::day{static_cast<unsigned>(*day)}};
    if (!date.ok()) {
        return std::nullopt;
    }
    return std::chrono::sys_days{date};
}

/// The time of day @p text names as `HH:MM`.
std::optional<std::chrono::minutes> parseClock(std::string_view text) {
    if (text.size() != 5 || text.at(2) != ':') {
        return std::nullopt;
    }
    auto const hours = digitsValue(text.substr(0, 2));
    auto const minutes = digitsValue(text.substr(3, 2));
    if (!hours || !minutes || *hours > 23 || *minutes > 59) {
        return std::nullopt;
    }
    return std::chrono::hours{*hours} + std::chrono::minutes{*minutes};
}

}  // namespace

// The year may be wider than four digits, as `formatLocal` writes it past 9999, so the fields are found from the end.
std::optional<morph::time::DateTime> parseLocal(std::string_view text, ui::DateMode mode, int offsetMinutes) {
    auto dayText = text;
    std::chrono::minutes clock{0};
    if (mode == ui::DateMode::DateTime) {
        if (text.size() < 16) {
            return std::nullopt;
        }
        auto const separator = text.at(text.size() - 6);
        auto const time = parseClock(text.substr(text.size() - 5));
        if ((separator != ' ' && separator != 'T') || !time) {
            return std::nullopt;
        }
        clock = *time;
        dayText = text.substr(0, text.size() - 6);
    }
    auto const day = parseDay(dayText);
    if (!day) {
        return std::nullopt;
    }
    return morph::time::DateTime{*day, clock - std::chrono::minutes{offsetMinutes}};
}

// The guard is what keeps a controlled input usable: a binding that writes back the text the user just typed must
// not replace the buffer, which would move the cursor to the end.
void TextInputImpl::setText(std::string_view text) {
    if (text != _field->text()) {
        // The application replaced the text: Ctrl+Z must not bring back what was typed over another value.
        _field->setText(text);
        _field->clearUndoHistory();
        // Nor is it the user's to commit as the focus leaves.
        _uncommitted = false;
        refresh();
    }
    _reported = std::string{_field->text()};
}

void TextInputImpl::setCursor(std::size_t offset) {
    // The scrolls around the focused field follow its cursor's row, and this moves the cursor without scrolling: the
    // row they follow stays until the cursor moves again.
    auto const followed = _field->focused() ? focusRow() : std::nullopt;
    _field->setCursor(ui::snapToCodePointStart(_field->text(), offset));
    _placed = followed ? std::optional{Placed{.cursor = _field->cursor(), .row = *followed}} : std::nullopt;
    refresh();
}

// A field as tall as its lines grows inside the scrolls around it, which follow the focused widget as a whole; this
// asks each to bring the cursor's own line into view.
void TextInputImpl::revealCursor() {
    _placed.reset();
    if (auto const row = focusRow()) {
        revealInScrolls(*this, *row);
    }
}

std::optional<int> TextInputImpl::focusRow() const {
    if (_mode != ui::TextInputMode::Multiline) {
        return std::nullopt;
    }
    if (_placed && _placed->cursor == _field->cursor()) {
        return _placed->row;
    }
    auto const before = _field->text().substr(0, _field->cursor());
    auto const line = static_cast<int>(std::ranges::count(before, '\n'));
    return controlSize().height - std::max(3, _field->lineCount()) + line;
}

void TextInputImpl::setPlaceholder(std::string_view placeholder) { assign(_placeholder, placeholder); }

void TextInputImpl::setOnChange(std::function<void(std::string)> onChange) { _onChange = std::move(onChange); }

void TextInputImpl::setOnSubmit(std::function<void(std::string)> onSubmit) { _onSubmit = std::move(onSubmit); }

void TextInputImpl::setOnCommit(std::function<void(std::string)> onCommit) { _onCommit = std::move(onCommit); }

// The mount never asks a multiline input for a unit or places.
void TextInputImpl::setUnit(std::string_view unit) {
    if (_mode == ui::TextInputMode::Multiline) {
        throw std::logic_error{"morph::tui: a multiline text input shows no unit"};
    }
    _unit = std::string{unit};
    refresh();
}

// The mount never asks a multiline input for a prefix.
void TextInputImpl::setPrefix(std::string_view prefix) {
    if (_mode == ui::TextInputMode::Multiline) {
        throw std::logic_error{"morph::tui: a multiline text input shows no prefix"};
    }
    _prefix = std::string{prefix};
    refresh();
}

// The mount never asks a multiline input to align its text.
void TextInputImpl::setAlign(ui::Align align) {
    if (_mode == ui::TextInputMode::Multiline) {
        throw std::logic_error{"morph::tui: a multiline text input's text starts at the leading edge"};
    }
    _alignEnd = align == ui::Align::End;
    refresh();
}

void TextInputImpl::setDecimals(int decimals) {
    if (_mode == ui::TextInputMode::Multiline) {
        throw std::logic_error{"morph::tui: a multiline text input takes no places"};
    }
    static_cast<void>(decimals);
}

// The mount never asks a multiline input for an icon.
void TextInputImpl::setEmphasis(ui::InputEmphasis emphasis) {
    if (_mode == ui::TextInputMode::Multiline) {
        throw std::logic_error{"morph::tui: a multiline text input takes no emphasis"};
    }
    _prominent = emphasis == ui::InputEmphasis::Prominent;
    refresh();
}

void TextInputImpl::setIcon(std::string_view icon) {
    if (_mode == ui::TextInputMode::Multiline) {
        throw std::logic_error{"morph::tui: a multiline text input shows no icon"};
    }
    _icon = std::string{icon};
    refresh();
}

::core::tui::Size TextInputImpl::controlSize() const {
    int const unit = _unit.empty() ? 0 : displayWidth(_unit) + 1;
    std::string_view const glyph = ui::iconGlyph(_icon);
    int const icon = glyph.empty() ? 0 : displayWidth(glyph) + 1;
    int const prefix = _prefix.empty() ? 0 : displayWidth(_prefix) + 1;
    int const width =
        std::max({20, displayWidth(_field->text()) + 1, displayWidth(_placeholder)}) + unit + icon + prefix;
    int const height = _mode == ui::TextInputMode::Multiline ? std::max(3, _field->lineCount()) : 1;
    return withCaption({.width = width, .height = height});
}

std::string TextInputImpl::probeText() const { return std::string{_field->text()}; }

void TextInputImpl::paintControl(::core::tui::Canvas& canvas) {
    auto control = paintCaption(canvas);
    std::string_view const glyph = ui::iconGlyph(_icon);
    int const iconWidth = glyph.empty() ? 0 : displayWidth(glyph) + 1;
    if (iconWidth > 0) {
        control.putString(0, 0, glyph, control.theme().textMuted);
    }
    int const prefixWidth = _prefix.empty() ? 0 : displayWidth(_prefix) + 1;
    if (prefixWidth > 0) {
        control.putString(0, iconWidth, _prefix, control.theme().textMuted);
    }
    int const start = iconWidth + prefixWidth;
    auto field = control.subcanvas(
        {.x = start, .y = 0, .width = std::max(0, control.width() - start), .height = control.height()});
    if (_unit.empty()) {
        paintText(field, marksWidth());
    } else {
        int const unitX = std::max(0, field.width() - marksWidth() - displayWidth(_unit));
        auto text = field.subcanvas({.x = 0, .y = 0, .width = std::max(0, unitX - 1), .height = field.height()});
        paintText(text, 0);
        field.putString(0, unitX, _unit, field.theme().textMuted);
    }
    paintMarks(control);
}

// The editable text in @p canvas. An end-aligned single-line field shows its text against the right edge while the
// text fits: as it is when unfocused, with the cursor's cell after it while focused. Another text, an empty field
// and a masked one are drawn from the start.
void TextInputImpl::paintText(::core::tui::Canvas& canvas, int reserved) {
    if (_mode == ui::TextInputMode::Multiline) {
        paintLines(canvas, canvas.width() - reserved);
        return;
    }
    int const textWidth = displayWidth(_field->text());
    int const room = canvas.width() - reserved - (_field->focused() ? 1 : 0);
    bool const aligned = _alignEnd && _mode == ui::TextInputMode::SingleLine && textWidth > 0 && textWidth < room;
    if (!aligned) {
        // Without the focus, a text wider than the field is cut with an ellipsis, as a one-line text is: the editor
        // shows it whole once focused.
        paintElidedField(*_field, *this, actionable(), canvas, _prominent, _mode == ui::TextInputMode::SingleLine,
                         reserved);
        return;
    }
    int const x = room - textWidth;
    if (!_field->focused()) {
        ::core::tui::Style text = canvas.theme().inputNormal;
        text.bold = _prominent;
        if (!actionable()) {
            text = canvas.theme().textMuted;
        }
        canvas.putString(0, x, _field->text(), text);
        return;
    }
    auto shifted =
        canvas.subcanvas({.x = x, .y = 0, .width = canvas.width() - reserved - x, .height = canvas.height()});
    paintField(*_field, *this, actionable(), shifted, _prominent);
}

// core::tui draws several lines from the first column and does not scroll them across, so a text wider than the field
// is drawn whole on a scratch buffer and the window that holds the cursor is copied from it.
// NOLINTNEXTLINE(readability-function-cognitive-complexity): one pass over the lines, the caret and the marks at the edges
void TextInputImpl::paintLines(::core::tui::Canvas& canvas, int width) {
    int widest = 0;
    for (auto const line : splitLines(_field->text())) {
        widest = std::max(widest, displayWidth(line));
    }
    int const whole = widest + 1;
    int const height = canvas.height();
    if (width <= 0 || height <= 0 || whole <= width || _field->lineCount() <= 1) {
        _firstColumn = 0;
        // One line is scrolled by the editor itself, within the cells the marks leave.
        auto line = canvas.subcanvas({.x = 0, .y = 0, .width = std::max(0, width), .height = height});
        paintElidedField(*_field, *this, actionable(), line, _prominent, false, 0);
        return;
    }
    ::core::tui::Buffer scratch{height, whole};
    scratch.setCursor(-1, -1);
    scratch.setCursorVisible(false);
    ::core::tui::Canvas lines{scratch, {.x = 0, .y = 0, .width = whole, .height = height}, canvas.theme()};
    paintField(*_field, *this, actionable(), lines, _prominent);
    auto const cursor = scratch.cursor();
    bool const following = _field->focused() && scratch.cursorVisible();
    if (!following) {
        _firstColumn = 0;
    } else if (cursor.x <= _firstColumn) {
        _firstColumn = std::max(0, cursor.x - 1);
    } else if (cursor.x >= _firstColumn + width - 1) {
        // One cell stays free past the cursor for the mark of a line that goes on.
        _firstColumn = cursor.x - width + 2;
    }
    _firstColumn = std::clamp(_firstColumn, 0, whole - width);
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a row, then the first column and the one past the last
    auto const holdsText = [&scratch](int row, int from, int past) {
        for (int col = from; col < past; ++col) {
            auto const* const cell = scratch.cellAt({.x = col, .y = row});
            if (cell != nullptr && (cell->isContinuation() || cell->grapheme != " ")) {
                return true;
            }
        }
        return false;
    };
    auto const marked = canvas.theme().textMuted;
    for (int row = 0; row < height; ++row) {
        for (int col = 0; col < width; ++col) {
            auto const* const from = scratch.cellAt({.x = _firstColumn + col, .y = row});
            if (from == nullptr || from->isContinuation()) {
                continue;
            }
            canvas.putString(row, col, from->grapheme, from->style);
        }
        if (holdsText(row, 0, _firstColumn)) {
            canvas.putString(row, 0, "‹", marked);
        }
        if (holdsText(row, _firstColumn + width, whole)) {
            canvas.putString(row, width - 1, "›", marked);
        }
    }
    if (following) {
        canvas.setCursor(cursor.y, cursor.x - _firstColumn);
    }
}

void TextInputImpl::edited() {
    std::string current{_field->text()};
    if (current == _reported) {
        return;
    }
    _reported = current;
    _uncommitted = true;
    auto const handler = _onChange;
    if (handler) {
        handler(std::move(current));
    }
}

// The commit runs first and may destroy this widget, so the submit is held by a copy taken before it.
void TextInputImpl::submitted() {
    auto const submit = _onSubmit;
    auto const commit = _onCommit;
    std::string const text{_field->text()};
    _uncommitted = false;
    if (commit) {
        commit(text);
    }
    if (submit) {
        submit(text);
    }
}

void TextInputImpl::left() {
    if (!_uncommitted) {
        return;
    }
    _uncommitted = false;
    auto const commit = _onCommit;
    if (commit) {
        commit(std::string{_field->text()});
    }
}

// The text is read as the old pattern wrote it and written in the new one, which could not read it.
void DateTimeInputImpl::setPattern(std::string_view pattern) {
    if (pattern == _pattern) {
        return;
    }
    auto const text = _field->text();
    auto const shown = text.empty() ? std::nullopt : instantOf(text);
    _pattern = pattern;
    if (shown) {
        _field->setText(shownOf(*shown));
        _field->clearUndoHistory();
        if (shown == _committed) {
            _committed = instantOf(_field->text());
        }
    }
    refresh();
}

std::string DateTimeInputImpl::shownOf(morph::time::DateTime instant) const {
    if (_pattern.empty()) {
        return formatLocal(instant, _mode, _offsetMinutes);
    }
    return ui::formatDate(_pattern, instant + std::chrono::minutes{_offsetMinutes}, _offsetMinutes);
}

std::optional<morph::time::DateTime> DateTimeInputImpl::instantOf(std::string_view text) const {
    if (_pattern.empty()) {
        return parseLocal(text, _mode, _offsetMinutes);
    }
    return ui::parseDate(_pattern, text, _offsetMinutes);
}

void DateTimeInputImpl::setValue(std::optional<morph::time::Timestamp> const& value) {
    auto const text = value && value->hasValue() ? shownOf(**value) : std::string{};
    if (text != _field->text()) {
        _field->setText(text);
        _field->clearUndoHistory();
    }
    _committed = instantOf(text);
    _invalid = false;
    refresh();
}

void DateTimeInputImpl::setOnChange(std::function<void(std::optional<morph::time::Timestamp>)> onChange) {
    _onChange = std::move(onChange);
}

::core::tui::Size DateTimeInputImpl::controlSize() const {
    // A pattern is as wide as what it writes, and a cell for the cursor.
    int width = _mode == ui::DateMode::Date ? 12 : 18;
    if (!_pattern.empty()) {
        width = displayWidth(ui::formatDate(_pattern, {}, _offsetMinutes)) + 2;
    }
    return withCaption({.width = width, .height = 1});
}

std::string DateTimeInputImpl::probeText() const { return std::string{_field->text()}; }

void DateTimeInputImpl::paintControl(::core::tui::Canvas& canvas) {
    auto control = paintCaption(canvas);
    paintElidedField(*_field, *this, actionable(), control, false, true, marksWidth());
    paintMarks(control);
}

void DateTimeInputImpl::settleEdit(bool keep) {
    if (keep) {
        left();
        return;
    }
    _invalid = false;
    _field->setText(_committed ? shownOf(*_committed) : std::string{});
    refresh();
    tellUnreadable(false);
}

void DateTimeInputImpl::tellUnreadable(bool unreadable) const {
    if (auto const told = _onUnreadable) {
        told(unreadable);
    }
}

void DateTimeInputImpl::startEdit(std::string_view text) {
    _invalid = false;
    _field->setText(std::string{text});
    refresh();
}

void DateTimeInputImpl::edited() { _invalid = false; }

void DateTimeInputImpl::submitted() { commitTyped(); }

// What is compared is the instant, not the text: what was set is shown to the minute, and `T` and a space spell the
// same instant.
void DateTimeInputImpl::left() {
    auto const text = _field->text();
    auto const typed = text.empty() ? std::nullopt : instantOf(text);
    if (!text.empty() && !typed) {
        commitTyped();
        return;
    }
    if (typed != _committed) {
        commit(typed);
        return;
    }
    auto const shown = typed ? shownOf(*typed) : std::string{};
    if (shown != text) {
        _field->setText(shown);
        refresh();
    }
    tellUnreadable(false);
}

void DateTimeInputImpl::commitTyped() {
    if (_field->text().empty()) {
        commit(std::nullopt);
        return;
    }
    if (auto const parsed = instantOf(_field->text()); parsed.has_value()) {
        // The shown text is cut to the minute: text that reads back as what was set is no edit, and reporting it
        // would cut the set value's seconds.
        if (parsed == _committed) {
            _invalid = false;
            refresh();
            tellUnreadable(false);
            return;
        }
        commit(parsed);
        return;
    }
    _invalid = true;
    refresh();
    tellUnreadable(true);
}

std::optional<EventResult> DateTimeInputImpl::intercept(::core::tui::KeyEvent const& key) {
    if (!isPlain(key)) {
        return std::nullopt;
    }
    auto const unit = _mode == ui::DateMode::Date ? kDay : std::chrono::minutes{1};
    if (key.key == KeyCode::Up) {
        step(unit);
    } else if (key.key == KeyCode::Down) {
        step(-unit);
    } else if (key.key == KeyCode::PageUp) {
        step(kDay);
    } else if (key.key == KeyCode::PageDown) {
        step(-kDay);
    } else {
        return std::nullopt;
    }
    return EventResult::Handled;
}

// An empty field steps from now; text that does not parse is left alone and marked. A step to a day the field
// could write but not read back, or not write at all, does nothing: committing it would clear the field.
void DateTimeInputImpl::step(std::chrono::minutes delta) {
    auto const text = _field->text();
    auto const current = text.empty() ? std::optional{morph::time::DateTime::now()} : instantOf(text);
    if (!current) {
        _invalid = true;
        refresh();
        return;
    }
    auto const next = *current + delta;
    if (instantOf(shownOf(next))) {
        commit(next);
    }
}

// What is reported is read back from the text shown, so it is the instant the user sees: local midnight in Date
// mode, the whole minute in DateTime mode.
void DateTimeInputImpl::commit(std::optional<morph::time::DateTime> value) {
    auto const text = value ? shownOf(*value) : std::string{};
    auto const shown = instantOf(text);
    _invalid = false;
    _field->setText(text);
    _committed = shown;
    refresh();
    auto const handler = _onChange;
    if (handler) {
        handler(shown.transform([](morph::time::DateTime instant) { return morph::time::Timestamp{instant}; }));
    }
}

void FilePickerImpl::setPath(std::string_view path) {
    if (path != _field->text()) {
        _field->setText(path);
        _field->clearUndoHistory();
        refresh();
    }
    _committed = std::string{_field->text()};
}

void FilePickerImpl::setOnPicked(std::function<void(std::string)> onPicked) { _onPicked = std::move(onPicked); }

::core::tui::Size FilePickerImpl::controlSize() const {
    int const text = displayWidth(_field->prompt()) + displayWidth(_field->text()) + 1;
    return {.width = std::max(30, text + marksWidth()), .height = 1};
}

std::string FilePickerImpl::probeText() const { return std::string{_field->text()}; }

void FilePickerImpl::paintControl(::core::tui::Canvas& canvas) {
    auto path = canvas.subcanvas(
        {.x = 0, .y = 0, .width = std::max(0, canvas.width() - marksWidth()), .height = canvas.height()});
    paintField(*_field, *this, actionable(), path);
    paintMarks(canvas);
}

void FilePickerImpl::submitted() { pick(); }

void FilePickerImpl::left() {
    if (_field->text() != _committed) {
        pick();
    }
}

void FilePickerImpl::pick() {
    std::string path{_field->text()};
    if (path.empty()) {
        // No path is no pick: the field goes back to the one it stands for.
        setPath(std::string{_committed});
        return;
    }
    _committed = path;
    auto const handler = _onPicked;
    if (handler) {
        handler(std::move(path));
    }
}

void ColorInputImpl::setValue(std::string_view value) {
    if (value != _field->text()) {
        _field->setText(value);
        _field->clearUndoHistory();
    }
    _committed = std::string{value};
    _refused.reset();
    refresh();
}

void ColorInputImpl::setSwatches(std::vector<ui::ColorSwatch> const& swatches) { assign(_swatches, swatches); }

ui::ColorSwatch const* ColorInputImpl::matching() const {
    auto const colour = ui::parseHexColor(_field->text());
    if (!colour) {
        return nullptr;
    }
    auto const found = std::ranges::find(_swatches, *colour, &ui::ColorSwatch::color);
    return found == _swatches.end() ? nullptr : &*found;
}

std::string ColorInputImpl::accessibleDescription() const {
    std::string text = TuiField::accessibleDescription();
    if (_refused) {
        std::string const message = ui::notAColorMessage(*_refused);
        text = text.empty() ? message : message + "\n" + text;
    }
    return text;
}

std::string ColorInputImpl::probeText() const { return std::string{_field->text()}; }

::core::tui::Size ColorInputImpl::controlSize() const {
    int longest = 0;
    for (ui::ColorSwatch const& swatch : _swatches) {
        longest = std::max(longest, displayWidth(swatch.label.empty() ? swatch.color : swatch.label));
    }
    // `#rrggbb` and a cell for the cursor, then the swatch's name between brackets.
    return withCaption({.width = 9 + (longest > 0 ? longest + 3 : 0), .height = 1});
}

void ColorInputImpl::paintControl(::core::tui::Canvas& canvas) {
    auto control = paintCaption(canvas);
    paintElidedField(*_field, *this, actionable(), control, false, true, marksWidth());
    if (ui::ColorSwatch const* const swatch = matching()) {
        std::string const name = "[" + (swatch->label.empty() ? swatch->color : swatch->label) + "]";
        int const x = displayWidth(_field->text()) + 2;
        if (x + displayWidth(name) <= control.width() - marksWidth()) {
            control.putString(0, x, name, control.theme().textMuted);
        }
    }
    paintMarks(control);
}

void ColorInputImpl::edited() {
    _refused.reset();
    refresh();
}

void ColorInputImpl::left() {
    if (_refused || _field->text() != _committed) {
        commitTyped();
    } else {
        tellUnreadable(false);
    }
}

void ColorInputImpl::commitTyped() {
    std::string const text{_field->text()};
    if (std::optional<std::string> const colour = ui::parseHexColor(text)) {
        commit(*colour);
        return;
    }
    _refused = text;
    refresh();
    tellUnreadable(true);
}

void ColorInputImpl::tellUnreadable(bool unreadable) const {
    if (auto const told = _onUnreadable) {
        told(unreadable);
    }
}

// The change handler may destroy this widget or re-apply its swatches, so the handlers and the colour are copies:
// nothing either handler reads belongs to the widget.
// NOLINTNEXTLINE(performance-unnecessary-value-param): the copy is the point, see above.
void ColorInputImpl::commit(std::string colour) {
    _field->setText(colour);
    _committed = colour;
    _refused.reset();
    refresh();
    auto const change = _onChange;
    auto const commit = _onCommit;
    if (change) {
        change(colour);
    }
    if (commit) {
        commit(colour);
    }
}

std::optional<EventResult> ColorInputImpl::intercept(::core::tui::KeyEvent const& key) {
    if (!isPlain(key) || _swatches.empty()) {
        return std::nullopt;
    }
    if (key.key == KeyCode::Up) {
        stepSwatch(-1);
    } else if (key.key == KeyCode::Down) {
        stepSwatch(1);
    } else {
        return std::nullopt;
    }
    return EventResult::Handled;
}

void ColorInputImpl::stepSwatch(int delta) {
    ui::ColorSwatch const* const current = matching();
    auto const count = static_cast<int>(_swatches.size());
    int next = delta > 0 ? 0 : count - 1;
    if (current != nullptr) {
        next = static_cast<int>(current - _swatches.data()) + delta;
        next = ((next % count) + count) % count;
    }
    commit(_swatches.at(static_cast<std::size_t>(next)).color);
}

}  // namespace morph::tui::detail
