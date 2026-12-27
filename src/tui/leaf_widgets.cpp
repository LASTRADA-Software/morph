// SPDX-License-Identifier: Apache-2.0

#include "tui/leaf_widgets.hpp"

#include <algorithm>
#include <array>
#include <core/tui/KeyCode.hpp>
#include <core/tui/Modifier.hpp>
#include <core/tui/Theme.hpp>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <morph/ui/theme.hpp>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "tui/container_widgets.hpp"
#include "tui/drag.hpp"

namespace morph::tui::detail {

namespace {

// A section heading and an overline are the muted style, bold: a step below a heading, which is bold body text. `Mono`
// is body text: a terminal draws every cell in one fixed-pitch font already. `Headline` and `Display` are bold, as
// `Heading` is, and `Small` is normal: a cell has one size. A caption is muted, as a muted note is; a label is normal
// text.
::core::tui::Style roleStyle(::core::tui::Theme const& theme, ui::TextRole role) {
    if (role == ui::TextRole::Muted || role == ui::TextRole::Caption) {
        return theme.textMuted;
    }
    if (role == ui::TextRole::Heading || role == ui::TextRole::Headline || role == ui::TextRole::Display) {
        return theme.textBold;
    }
    if (role == ui::TextRole::Error) {
        return theme.error;
    }
    if (role == ui::TextRole::Success) {
        return theme.success;
    }
    if (role == ui::TextRole::Section || role == ui::TextRole::Overline) {
        ::core::tui::Style section = theme.textMuted;
        section.bold = true;
        return section;
    }
    return theme.textNormal;
}

/// A button's style: disabled while out of the user's reach, else by focus.
::core::tui::Style const& buttonStyle(::core::tui::Theme const& theme, bool reachable, bool focused) {
    if (!reachable) {
        return theme.buttonDisabled;
    }
    return focused ? theme.buttonFocused : theme.buttonNormal;
}

/// A list item's style: disabled while out of the user's reach, else focus first, as a list's cursor row is, then
/// selection.
::core::tui::Style const& itemStyle(::core::tui::Theme const& theme, bool reachable, bool focused, bool selected) {
    if (!reachable) {
        return theme.buttonDisabled;
    }
    if (focused) {
        return theme.buttonFocused;
    }
    return selected ? theme.listItemSelected : theme.textNormal;
}

/// A checkbox's or a slider's style: muted while out of the user's reach, else by focus.
::core::tui::Style const& checkboxStyle(::core::tui::Theme const& theme, bool reachable, bool focused) {
    if (!reachable) {
        return theme.textMuted;
    }
    return focused ? theme.buttonFocused : theme.textNormal;
}

}  // namespace

void TextImpl::setText(std::string_view text) {
    _text = printable(text);
    _runs.clear();
    refresh();
}

namespace {

// The part of @p text that fits @p room cells, then an ellipsis in one more cell. The text is wider than @p room, so
// with the mark after it, it is always cut.
std::string cutWithMark(std::string_view text, int room) { return elidedLine(std::string{text} + "…", room + 1); }

// @p runs laid end to end on one line of @p width cells: a line break reads as a space. When the runs together are
// wider, the run the cut falls in ends in an ellipsis in the last cell, and the runs after it are dropped; a run
// that just fits before the cut leaves the mark to the next one.
std::vector<ui::TextSpan> elidedRuns(std::vector<ui::TextSpan> runs, int width) {
    int total = 0;
    for (ui::TextSpan& run : runs) {
        std::ranges::replace(run.text, '\n', ' ');
        total += displayWidth(run.text);
    }
    if (total <= width) {
        return runs;
    }
    int room = width - 1;
    for (std::size_t index = 0; index < runs.size(); ++index) {
        int const advance = displayWidth(runs.at(index).text);
        if (advance > room) {
            runs.at(index).text = cutWithMark(runs.at(index).text, room);
            runs.resize(index + 1);
            break;
        }
        room -= advance;
    }
    return runs;
}

// @p runs laid out on lines of @p width cells, a line break starting the next line: each line that is wider than
// @p width, its runs taken together, ends in an ellipsis in its last cell, and the runs after the cut on that line
// are dropped.
std::vector<ui::TextSpan> elidedRunLines(std::vector<ui::TextSpan> runs, int width) {
    // The width of each line, across the runs it is made of.
    std::vector<int> lineWidths{0};
    for (ui::TextSpan const& run : runs) {
        bool first = true;
        for (auto const line : splitLines(run.text)) {
            if (!first) {
                lineWidths.push_back(0);
            }
            first = false;
            lineWidths.back() += displayWidth(line);
        }
    }
    std::size_t lineAt = 0;
    int room = lineWidths.front() > width ? width - 1 : width;
    bool cut = false;
    for (ui::TextSpan& run : runs) {
        std::string kept;
        bool first = true;
        for (auto const line : splitLines(run.text)) {
            if (!first) {
                kept += '\n';
                ++lineAt;
                room = lineWidths.at(lineAt) > width ? width - 1 : width;
                cut = false;
            }
            first = false;
            if (cut) {
                continue;
            }
            int const advance = displayWidth(line);
            if (advance > room) {
                kept += cutWithMark(line, room);
                cut = true;
            } else {
                kept += line;
                room -= advance;
            }
        }
        run.text = std::move(kept);
    }
    return runs;
}

}  // namespace

void TextImpl::setSpans(std::vector<ui::TextSpan> const& spans) {
    _runs = spans;
    for (ui::TextSpan& run : _runs) {
        run.text = printable(run.text);
    }
    _text = ui::spansText(_runs);
    refresh();
}

void TextImpl::setDescription(std::string_view description) {
    static_cast<void>(description);
    throw std::logic_error{"morph::tui: a text is not described"};
}

void TextImpl::setCaptionHint(std::string_view hint) {
    static_cast<void>(hint);
    throw std::logic_error{"morph::tui: a text has no caption to hint after"};
}

void TextImpl::setTone(ui::Tone tone) { assign(_tone, tone); }

void TextImpl::setElided(Elision elision) {
    if (_elision != elision) {
        _elision = elision;
        refresh();
    }
}

int TextImpl::leastWidth() const {
    // A mono text is never broken across rows, so it is no narrower than it is.
    if (_role == ui::TextRole::Mono) {
        return controlSize().width;
    }
    int widest = 0;
    std::size_t start = 0;
    auto const isBlank = [](char letter) {
        return letter == ' ' || letter == '\n' || letter == '\t' || letter == '\r';
    };
    while (start <= _text.size()) {
        std::size_t end = start;
        while (end < _text.size() && !isBlank(_text.at(end))) {
            ++end;
        }
        widest = std::max(widest, displayWidth(std::string_view{_text}.substr(start, end - start)));
        start = end + 1;
    }
    return widest + (required() ? displayWidth(kRequiredMark) : 0);
}

void TextImpl::setAlign(ui::TextAlign align) { assign(_align, align); }

void TextImpl::setRole(ui::TextRole role) { assign(_role, role); }

::core::tui::Size TextImpl::controlSize() const {
    auto const lines = splitLines(_text);
    int width = displayWidth(lines.front()) + stateMarksWidth();
    for (auto const line : lines) {
        width = std::max(width, displayWidth(line));
    }
    // A required text's mark follows its last line, so the cells it takes count, and a row that gives the text its
    // natural width does not draw the mark over its last characters.
    if (required()) {
        width = std::max(width, displayWidth(lines.back()) + displayWidth(kRequiredMark));
    }
    return {.width = width, .height = static_cast<int>(lines.size())};
}

void TextImpl::paintControl(::core::tui::Canvas& whole) {
    // The state marks stand at the right edge of the first row, so a text of one line ends before them.
    int const reserved = splitLines(_text).size() == 1 ? std::min(stateMarksWidth(), whole.width()) : 0;
    auto canvas = whole.subcanvas({.x = 0, .y = 0, .width = whole.width() - reserved, .height = whole.height()});
    ::core::tui::Style style = roleStyle(canvas.theme(), _role);
    if (_tone != ui::Tone::Neutral) {
        // The tone is the colour; the role keeps its weight.
        style.fg = toneStyle(canvas.theme(), _tone).fg;
    }
    ui::TextAlign const alignment = _align.value_or(ui::TextAlign::Start);
    if (!_runs.empty()) {
        if (_elision == Elision::OneLine) {
            paintRuns(canvas, elidedRuns(_runs, canvas.width()), style, false, 0, 0, alignment);
        } else if (_elision == Elision::PerLine) {
            paintRuns(canvas, elidedRunLines(_runs, canvas.width()), style, true, 0, 0, alignment);
        } else {
            paintRuns(canvas, _runs, style, true, 0, 0, alignment);
        }
    } else {
        bool const elide = _elision != Elision::None || _role == ui::TextRole::Mono;
        int row = 0;
        for (auto const line : splitLines(_text)) {
            if (row >= canvas.height()) {
                break;
            }
            int const marks = row == 0 && reserved == 0 ? stateMarksWidth() : 0;
            int const room = std::max(0, canvas.width() - marks);
            std::string const shown = elide ? elidedLine(line, room) : std::string{line};
            int const column = alignedOffset(alignOfText(alignment), displayWidth(shown), room);
            canvas.putString(row, column, shown, style);
            ++row;
        }
    }
    paintMarks(whole, false);
    // The required mark after the last line's end; given less than that, at the right edge.
    auto const lines = splitLines(_text);
    auto const last = static_cast<int>(lines.size()) - 1;
    if (required() && last < canvas.height()) {
        int const mark = displayWidth(kRequiredMark);
        int const lineWidth = displayWidth(lines.back());
        int const start = alignedOffset(alignOfText(alignment), lineWidth, canvas.width());
        canvas.putString(last, std::max(0, std::min(start + lineWidth, canvas.width() - mark)), kRequiredMark,
                         canvas.theme().error);
    }
}

void ButtonImpl::setLabel(std::string_view label) { assign(_label, label); }

void ButtonImpl::setOnClick(ui::Action onClick) { _onClick = std::move(onClick); }

void ButtonImpl::setEmphasis(ui::ButtonEmphasis emphasis) { assign(_emphasis, emphasis); }

void ButtonImpl::setIcon(std::string_view icon) { assign(_icon, icon); }

void ButtonImpl::setAccessibleName(std::string_view name) {
    applyAccessibleName(name);
    refresh();
}

void ButtonImpl::setStyle(ui::ButtonStyle style) { assign(_style, style); }

void ButtonImpl::setShape(ui::ControlShape shape) { assign(_square, shape == ui::ControlShape::Square); }

void ButtonImpl::setSize(ui::ButtonSize size) { assign(_size, size); }

void ButtonImpl::setWeight(int weight) { assign(_bold, weight >= 600); }

void ButtonImpl::setSelected(bool selected) { assign(_selected, selected); }

std::string ButtonImpl::caption() const {
    std::string_view const glyph = ui::iconGlyph(_icon);
    if (glyph.empty()) {
        // An icon-only button whose icon has no glyph names itself, so it is never an empty bracket.
        return _label.empty() ? accessibleName() : _label;
    }
    return std::string{glyph} + " " + _label;
}

// A push button's brackets and their spaces, or an item's space either side.
ButtonImpl::~ButtonImpl() {
    if (_content != nullptr) {
        forget(*_content);
    }
}

ui::ContainerWidget& ButtonImpl::content() {
    if (_content == nullptr) {
        auto stack = std::make_unique<StackImpl>(context(), ui::Axis::Vertical);
        attach(*stack);
        _content = std::move(stack);
        refresh();
    }
    return dynamic_cast<ui::ContainerWidget&>(*_content);
}

std::vector<::core::tui::Rect> ButtonImpl::childAreas(::core::tui::Size size) const {
    if (_content == nullptr) {
        return {};
    }
    // One cell in from the leading edge, where an item's label starts.
    return {{.x = 1, .y = 0, .width = std::max(0, size.width - 1), .height = size.height}};
}

// An item, and a button with content, fill what they are given; any other button is its caption at the slot's start.
bool ButtonImpl::actsAt(::core::tui::Point cell) const {
    if (_content != nullptr || _style == ui::ButtonStyle::Item) {
        return true;
    }
    return cell.y == 0 && cell.x < measureNatural().width;
}

void ButtonImpl::click(::core::tui::Point cell) {
    static_cast<void>(cell);
    activate();
}

::core::tui::Size ButtonImpl::measureNatural() const {
    if (_content != nullptr) {
        ::core::tui::Size const inner = requestedSize(*_content);
        return {.width = inner.width + 1, .height = std::max(1, inner.height)};
    }
    int const brackets = _size == ui::ButtonSize::Small || _square ? 2 : 4;
    return {.width = displayWidth(caption()) + (_style == ui::ButtonStyle::Item ? 2 : brackets), .height = 1};
}

void ButtonImpl::paint(::core::tui::Canvas& canvas) {
    // Primary is bold, danger bold in the error colour, danger outlined in the error colour and not bold, which
    // keeps it apart from both; ghost falls back to Normal's plain style; none changes a disabled button's look.
    ::core::tui::Style style = buttonStyle(canvas.theme(), actionable(), hasFocus());
    if (actionable() && (_emphasis == ui::ButtonEmphasis::Primary || _emphasis == ui::ButtonEmphasis::Danger)) {
        style.bold = true;
    }
    if (actionable() && (_emphasis == ui::ButtonEmphasis::Danger || _emphasis == ui::ButtonEmphasis::DangerOutline)) {
        style.fg = canvas.theme().error.fg;
    }
    if (_bold) {
        style.bold = *_bold;
    }
    if (_style == ui::ButtonStyle::Item) {
        // An item is a line of a list: unbracketed and padded to its slot, so the selected and the focused one read as
        // a highlighted row. Focus wins over selection, as the cursor row of a list does.
        ::core::tui::Theme const& theme = canvas.theme();
        ::core::tui::Style const& line = itemStyle(theme, actionable(), hasFocus(), _selected);
        if (_content != nullptr) {
            // Every row of the slot on the line's style, and the content over it.
            canvas.fill(canvas.area(), ' ', line);
            placeChildren(childAreas(canvas.size()));
            return;
        }
        std::string text = " " + caption();
        text.append(static_cast<std::size_t>(std::max(0, canvas.width() - displayWidth(text))), ' ');
        canvas.putString(0, 0, text, line);
        return;
    }
    // A selected push button draws its caption in the list's selected style and keeps its brackets, so it is as wide
    // as an unselected one and still reads as a button.
    bool const small = _size == ui::ButtonSize::Small || _square;
    int const inset = small ? 1 : 2;
    canvas.putString(0, 0, small ? "[" : "[ ", style);
    std::string const shown = caption();
    canvas.putString(0, inset, shown, _selected ? canvas.theme().listItemSelected : style);
    canvas.putString(0, inset + displayWidth(shown), small ? "]" : " ]", style);
}

::core::tui::EventResult ButtonImpl::key(::core::tui::KeyEvent const& key) {
    if (!isActivation(key)) {
        return ::core::tui::EventResult::Ignored;
    }
    activate();
    return ::core::tui::EventResult::Handled;
}

void ButtonImpl::activate() {
    if (!actionable()) {
        return;
    }
    auto const handler = _onClick;
    if (handler) {
        handler();
    }
}

void CheckboxImpl::setLabel(std::string_view label) { assign(_label, label); }

void CheckboxImpl::setChecked(bool checked) { assign(_checked, checked); }

void CheckboxImpl::setOnToggle(std::function<void(bool)> onToggle) { _onToggle = std::move(onToggle); }

::core::tui::Size CheckboxImpl::controlSize() const {
    return {.width = displayWidth(_label) + 4 + marksWidth(), .height = 1};
}

bool CheckboxImpl::actsAt(::core::tui::Point cell) const { return cell.y == 0 && cell.x < displayWidth(_label) + 4; }

void CheckboxImpl::paintControl(::core::tui::Canvas& canvas) {
    canvas.putString(0, 0, std::string{_checked ? "[x] " : "[ ] "} + _label,
                     checkboxStyle(canvas.theme(), actionable(), hasFocus()));
    paintMarks(canvas);
}

// Space only: Enter goes on outwards, so a dialog's default runs from a focused check box as from a field.
::core::tui::EventResult CheckboxImpl::key(::core::tui::KeyEvent const& key) {
    if (::core::tui::withoutLockKeys(key.modifiers) != ::core::tui::Modifier::None || key.codepoint != U' ') {
        return ::core::tui::EventResult::Ignored;
    }
    activate();
    return ::core::tui::EventResult::Handled;
}

// Optimistic, like a text field: the box shows the new state at once, and a binding that
// disagrees sets it back through setChecked.
void CheckboxImpl::activate() {
    if (!actionable() || readOnly()) {
        return;
    }
    _checked = !_checked;
    refresh();
    auto const handler = _onToggle;
    if (handler) {
        handler(_checked);
    }
}

namespace {

// ASCII frames: every terminal draws them, each one cell wide.
constexpr std::array<std::string_view, 4> kSpinner{"|", "/", "-", "\\"};

/// How far @p upper lies above @p lower, which must not exceed it; unsigned, as the two ends of an int64 range may lie
/// further apart than int64 reaches.
std::uint64_t distance(std::int64_t lower, std::int64_t upper) noexcept {
    return static_cast<std::uint64_t>(upper) - static_cast<std::uint64_t>(lower);
}

}  // namespace

BusyImpl::~BusyImpl() {
    std::erase(context().busy, this);
    countSpinners(context());
}

void BusyImpl::setActive(bool active) {
    if (active == _active) {
        return;
    }
    _active = active;
    if (active) {
        context().busy.push_back(this);
    } else {
        std::erase(context().busy, this);
    }
    countSpinners(context());
    refresh();
}

void BusyImpl::setLabel(std::string_view label) { assign(_label, label); }

::core::tui::Size BusyImpl::measureNatural() const {
    if (!_active) {
        return {.width = 0, .height = 0};
    }
    return {.width = 2 + displayWidth(_label), .height = 1};
}

void BusyImpl::paint(::core::tui::Canvas& canvas) {
    if (!_active) {
        return;
    }
    auto const frame = kSpinner.at(context().animationFrame % kSpinner.size());
    canvas.putString(0, 0, std::string{frame} + " " + _label, canvas.theme().textAccent);
}

void SliderImpl::setRange(std::int64_t minimum, std::int64_t maximum, std::int64_t step) {
    _minimum = minimum;
    _maximum = std::max(minimum, maximum);
    _step = std::max<std::int64_t>(1, step);
    _value = std::clamp(_value, _minimum, _maximum);
    refresh();
}

void SliderImpl::setValue(std::int64_t value) { assign(_value, std::clamp(value, _minimum, _maximum)); }

void SliderImpl::setValueText(std::string_view text) { assign(_valueText, text); }

void SliderImpl::setOnChange(std::function<void(std::int64_t)> onChange) { _onChange = std::move(onChange); }

void SliderImpl::setOnCommit(std::function<void(std::int64_t)> onCommit) { _onCommit = std::move(onCommit); }

std::string SliderImpl::probeText() const { return _valueText.empty() ? std::to_string(_value) : _valueText; }

std::string SliderImpl::accessibleDescription() const {
    std::string const described = TuiField::accessibleDescription();
    return _valueText.empty() || described.empty() ? _valueText + described : _valueText + "\n" + described;
}

::core::tui::Size SliderImpl::controlSize() const {
    constexpr int kWidth = 24;
    constexpr int kLeastTrack = 8;
    // The track's two brackets and the space before the text.
    constexpr int kAround = 3;
    return {.width = std::max(kWidth, kLeastTrack + kAround + displayWidth(_valueText)) + marksWidth(), .height = 1};
}

std::int64_t SliderImpl::stepAbove() const {
    return distance(_value, _maximum) <= static_cast<std::uint64_t>(_step) ? _maximum : _value + _step;
}

std::int64_t SliderImpl::stepBelow() const {
    return distance(_minimum, _value) <= static_cast<std::uint64_t>(_step) ? _minimum : _value - _step;
}

// Exact while the product fits in 64 bits, which it does for any range a person drags across; past that, close.
int SliderImpl::knobCell(int cells) const {
    auto const span = distance(_minimum, _maximum);
    auto const offset = distance(_minimum, _value);
    auto const scale = static_cast<std::uint64_t>(std::max(0, cells - 1));
    if (span == 0 || scale == 0) {
        return 0;
    }
    std::uint64_t cell = 0;
    if (offset <= std::numeric_limits<std::uint64_t>::max() / scale) {
        cell = offset * scale / span;
    } else {
        cell = static_cast<std::uint64_t>(static_cast<long double>(offset) / static_cast<long double>(span) *
                                          static_cast<long double>(scale));
    }
    return static_cast<int>(std::min(cell, scale));
}

void SliderImpl::paintControl(::core::tui::Canvas& canvas) {
    auto const label = probeText();
    int const track = std::max(3, canvas.width() - displayWidth(label) - 3 - marksWidth());
    _track = track;
    int const knob = knobCell(track);
    std::string bar = "[";
    bar.append(static_cast<std::size_t>(knob), '=');
    bar += '|';
    bar.append(static_cast<std::size_t>(track - knob - 1), '-');
    bar += "] ";
    bar += label;
    canvas.putString(0, 0, bar, checkboxStyle(canvas.theme(), actionable(), hasFocus()));
    paintMarks(canvas);
}

::core::tui::EventResult SliderImpl::key(::core::tui::KeyEvent const& key) {
    using ::core::tui::KeyCode;
    if (::core::tui::withoutLockKeys(key.modifiers) != ::core::tui::Modifier::None) {
        return ::core::tui::EventResult::Ignored;
    }
    if (key.key == KeyCode::Left) {
        moveTo(stepBelow(), true);
    } else if (key.key == KeyCode::Right) {
        moveTo(stepAbove(), true);
    } else if (key.key == KeyCode::Home) {
        moveTo(_minimum, true);
    } else if (key.key == KeyCode::End) {
        moveTo(_maximum, true);
    } else {
        return ::core::tui::EventResult::Ignored;
    }
    return ::core::tui::EventResult::Handled;
}

// The track starts one cell in, past the "[".
void SliderImpl::pressAt(::core::tui::Point cell) {
    int const position = cell.x - 1;
    _following = position >= 0 && position < _track;
    _moved = false;
    if (_following) {
        moveTo(valueAt(position), false);
    }
}

void SliderImpl::dragTo(::core::tui::Point cell) {
    if (_following) {
        moveTo(valueAt(cell.x - 1), false);
    }
}

// The offset along the range is rounded to the nearest cell's worth and then to the nearest step, unsigned, as the
// range may span all of int64; exact while the product fits in 64 bits. A step past the maximum stops there.
std::int64_t SliderImpl::valueAt(int position) const {
    auto const last = static_cast<std::uint64_t>(std::max(1, _track - 1));
    auto const cell = static_cast<std::uint64_t>(std::clamp(position, 0, std::max(0, _track - 1)));
    auto const span = distance(_minimum, _maximum);
    std::uint64_t offset = 0;
    if (span <= (std::numeric_limits<std::uint64_t>::max() - last) / std::max<std::uint64_t>(cell, 1)) {
        offset = ((span * cell) + (last / 2)) / last;
    } else {
        offset = static_cast<std::uint64_t>(static_cast<long double>(span) * static_cast<long double>(cell) /
                                            static_cast<long double>(last));
    }
    offset = std::min(offset, span);
    auto const step = static_cast<std::uint64_t>(_step);
    auto const below = offset / step * step;
    auto const rest = offset - below;
    auto snapped = below;
    if (rest >= step - rest) {
        snapped = step > span - below ? span : below + step;
    }
    return static_cast<std::int64_t>(static_cast<std::uint64_t>(_minimum) + snapped);
}

// Both handlers may destroy this slider, so they are copied before either runs, and nothing is touched after the
// first call. A pointer move is not finished: it waits for the press to end.
void SliderImpl::moveTo(std::int64_t value, bool finished) {
    auto const next = std::clamp(value, _minimum, _maximum);
    if (next == _value || readOnly()) {
        return;
    }
    _value = next;
    if (!finished) {
        _moved = true;
    }
    refresh();
    auto const onChange = _onChange;
    auto const onCommit = finished ? _onCommit : std::function<void(std::int64_t)>{};
    if (onChange) {
        onChange(next);
    }
    if (onCommit) {
        onCommit(next);
    }
}

bool SliderImpl::pressEnded() {
    bool const moved = _moved;
    _moved = false;
    // A drag key turns the press into a drag-and-drop once the pointer moves, and that gesture's release is the drag
    // controller's: the slider did not finish a move of its own.
    if (!moved || context().drag->dragging()) {
        return false;
    }
    auto const value = _value;
    auto const onCommit = _onCommit;
    if (onCommit) {
        onCommit(value);
    }
    return true;
}

}  // namespace morph::tui::detail
