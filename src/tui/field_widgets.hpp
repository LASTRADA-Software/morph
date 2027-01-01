// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <chrono>
#include <core/tui/Canvas.hpp>
#include <core/tui/EditAction.hpp>
#include <core/tui/InputEvent.hpp>
#include <core/tui/InputField.hpp>
#include <core/tui/KeyBindings.hpp>
#include <core/tui/KeyCode.hpp>
#include <cstddef>
#include <functional>
#include <memory>
#include <morph/ui/backend.hpp>
#include <morph/ui/view.hpp>
#include <morph/util/datetime.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "tui/widget.hpp"

namespace morph::tui::detail {

/// What a field's view asks the widget that owns it.
class FieldOwner {
public:
    FieldOwner() = default;
    virtual ~FieldOwner() = default;
    FieldOwner(FieldOwner const&) = delete;
    FieldOwner& operator=(FieldOwner const&) = delete;
    FieldOwner(FieldOwner&&) = delete;
    FieldOwner& operator=(FieldOwner&&) = delete;

    /// The buffer or the cursor changed by the user's doing. It may call a handler, which may destroy the widget:
    /// the view touches nothing after it.
    virtual void edited() = 0;
    /// Enter was pressed. Like `edited`, it may end in a handler that destroys the widget.
    virtual void submitted() = 0;
    /// Whether Enter stops at the field. When it does not, the field still commits on Enter, and the key then goes on
    /// outwards to the ancestors' chords (a dialog's default).
    [[nodiscard]] virtual bool submits() const = 0;
    /// The focus left the field while the user could reach it. Like `edited`, it may end in a handler that destroys
    /// the widget.
    virtual void left() = 0;
    /// A key the owner handles before the field does; nullopt lets the field have it. Like `edited`, it may end in a
    /// handler that destroys the widget.
    [[nodiscard]] virtual std::optional<::core::tui::EventResult> intercept(::core::tui::KeyEvent const& key) = 0;
    /// Shown while the field is empty.
    [[nodiscard]] virtual std::string_view placeholder() const = 0;
    /// Whether to mark the field as holding text that does not parse.
    [[nodiscard]] virtual bool invalid() const = 0;
};

/// The view of a field widget: a core::tui::InputField that @p owner paints and whose input reaches it only while it
/// is actionable, and that reports edits, Enter, the keys it lets the owner intercept and the focus leaving to
/// @p fields. The focus leaving reports nothing while @p owner is being destroyed or cannot be reached: a closed
/// dialog's field is abandoned, not committed.
///
/// It leaves Tab, Shift+Tab and Esc to the frontend and to dialogs: InputField would clear its buffer on Esc and
/// cycle an agent mode on Shift+Tab. Its class lives in field_widgets.cpp, for the reason `makeView` gives.
[[nodiscard]] std::unique_ptr<::core::tui::InputField> makeFieldView(WidgetBase& owner, FieldOwner& fields);
/// Draws @p field into @p canvas as InputField does (muted while the user cannot reach it), then @p fields'
/// placeholder while it is empty and a `!` in the last column while @p fields marks it invalid. The text cursor is
/// left as it was unless @p field has the focus: InputField always sets it, and the last field drawn would win.
/// The text is bold while @p strong: a prominent input's.
void paintField(::core::tui::InputField& field, FieldOwner const& fields, bool reachable, ::core::tui::Canvas& canvas,
                bool strong = false);

/// Draws @p field as `paintField` does, except that an @p elidable field that has no focus and holds text wider than
/// its room is drawn from the start, cut with an ellipsis, as a one-line text is: the value is not changed, and the
/// editor shows it whole once it has the focus. The room is the canvas less @p reserved cells (the control's marks
/// that `paintMarks` draws over the canvas's last cells) and one more while @p fields marks the field invalid, where
/// `paintField` puts its `!`, so the ellipsis is never under a mark.
/// @param elidable Whether the field is a single-line, unmasked one.
/// @param reserved The cells at the canvas's right edge that something else draws over.
void paintElidedField(::core::tui::InputField& field, FieldOwner const& fields, bool reachable,
                      ::core::tui::Canvas& canvas, bool strong, bool elidable, int reserved);

/// @p instant as text in the display zone @p offsetMinutes east of UTC: `YYYY-MM-DD` or `YYYY-MM-DD HH:MM`;
/// empty for one outside the years -32767 to 32767, which no calendar date holds.
[[nodiscard]] std::string formatLocal(morph::time::DateTime instant, ui::DateMode mode, int offsetMinutes);
/// The instant @p text names in the display zone, or nullopt; DateTime mode accepts a space or a `T`.
[[nodiscard]] std::optional<morph::time::DateTime> parseLocal(std::string_view text, ui::DateMode mode,
                                                              int offsetMinutes);

/// TextInput: single-line, multiline or masked.
///
/// Enter submits a single-line or masked field. In a multiline one Enter starts a new line, as Shift+Enter and
/// Alt+Enter do: most terminals send Shift+Enter as a plain Enter, so it would otherwise be unreachable, and a
/// multiline field never submits. Ctrl+End then Ctrl+U empties the field in every mode.
class TextInputImpl final : public TuiField<ui::TextInputWidget>, private FieldOwner {
public:
    TextInputImpl(Context& context, ui::TextInputMode mode)
        : TuiField{context}, _mode{mode}, _field{&adopt(makeFieldView(*this, *this))} {
        _field->setMasked(mode == ui::TextInputMode::Password);
        _field->setMultiline(mode == ui::TextInputMode::Multiline);
        if (mode == ui::TextInputMode::Multiline) {
            _field->keyBindings().bind(::core::tui::KeyChord::fromKey(::core::tui::KeyCode::Enter),
                                       ::core::tui::EditAction::InsertNewline);
        }
    }
    void setText(std::string_view text) override;
    void setCursor(std::size_t offset) override;
    void revealCursor() override;
    /// The cursor's line, in a multi-line field.
    [[nodiscard]] std::optional<int> focusRow() const override;
    void setPlaceholder(std::string_view placeholder) override;
    void setOnChange(std::function<void(std::string)> onChange) override;
    void setOnSubmit(std::function<void(std::string)> onSubmit) override;
    void setOnCommit(std::function<void(std::string)> onCommit) override;
    void setUnit(std::string_view unit) override;
    /// The prefix is drawn muted before the text, after the icon.
    void setPrefix(std::string_view prefix) override;
    /// Every face of a terminal is monospace, so a mono field draws nothing new.
    void setMono(bool mono) override { static_cast<void>(mono); }
    /// A terminal field shows each line as written and scrolls sideways, so there is no wrapping to turn off.
    void setWrap(bool wrap) override { static_cast<void>(wrap); }
    /// An end-aligned field draws its text against the field's right edge while the text fits.
    void setAlign(ui::Align align) override;
    void setDecimals(int decimals) override;
    void setIcon(std::string_view icon) override;
    /// A prominent input draws its text bold; the field's background is unchanged.
    void setEmphasis(ui::InputEmphasis emphasis) override;
    void setCaption(std::string_view label, bool shown) override { showCaption(label, shown); }
    /// Where the cursor is, as a byte offset into the text shown.
    [[nodiscard]] std::size_t cursor() const noexcept { return _field->cursor(); }
    [[nodiscard]] bool wantsFocus() const override { return true; }
    /// The prefix, the messages, the description, then the unit, so a listener hears the value between them.
    [[nodiscard]] std::string accessibleDescription() const override {
        std::string text = TuiField::accessibleDescription();
        if (!_prefix.empty()) {
            text = text.empty() ? _prefix : _prefix + "\n" + text;
        }
        if (!_unit.empty()) {
            text += text.empty() ? _unit : "\n" + _unit;
        }
        return text;
    }
    [[nodiscard]] std::string probeText() const override;

protected:
    [[nodiscard]] ::core::tui::Size controlSize() const override;
    void paintControl(::core::tui::Canvas& canvas) override;

private:
    /// Draws the text in @p canvas; @p reserved cells at its right edge are drawn over by the control's marks.
    void paintText(::core::tui::Canvas& canvas, int reserved);
    /// Draws a multi-line text in the first @p width columns, scrolled sideways to the cursor.
    void paintLines(::core::tui::Canvas& canvas, int width);
    void edited() override;
    void submitted() override;
    /// Only a field given a submit handler takes Enter for itself.
    [[nodiscard]] bool submits() const override { return static_cast<bool>(_onSubmit); }
    void left() override;
    [[nodiscard]] std::optional<::core::tui::EventResult> intercept(::core::tui::KeyEvent const& /*key*/) override {
        return std::nullopt;
    }
    [[nodiscard]] std::string_view placeholder() const override { return _placeholder; }
    [[nodiscard]] bool invalid() const override { return false; }

    /// A cursor `setCursor` placed in the focused field, with the row the scrolls around it followed before.
    struct Placed {
        std::size_t cursor = 0;
        int row = 0;
    };

    ui::TextInputMode _mode;
    std::optional<Placed> _placed;
    ::core::tui::InputField* _field;
    int _firstColumn = 0;  ///< The first column a multi-line text wider than the field is drawn from.
    std::string _reported;
    std::string _placeholder;
    std::string _unit;  ///< Drawn muted at the right edge, before the marks; the editable width ends a cell before it.
    std::string _prefix;     ///< Drawn muted before the text, after the icon.
    bool _alignEnd = false;  ///< Whether the text is drawn against the field's right edge while it fits.
    std::string _icon;  ///< A framework icon name draws as a glyph before the field; any other name draws nothing.
    std::function<void(std::string)> _onChange;
    std::function<void(std::string)> _onSubmit;
    std::function<void(std::string)> _onCommit;
    bool _uncommitted = false;  ///< Whether the user edited the text since the last commit.
    bool _prominent = false;    ///< Whether it is the screen's focal field.
};

/// DateTimeInput: an ISO-style field in a display zone. Up/Down step by a day (Date) or a minute (DateTime),
/// PageUp/PageDown by a day. Enter commits what was typed, or clears the value when the field is empty; so does the
/// focus leaving, when the text names another instant than the one last set or committed (the same instant spelt
/// differently is only rewritten). Text that does not parse is marked
/// with a `!` and reported as nothing. What it reports is the instant its text names: local midnight in Date mode, a
/// whole minute in DateTime mode.
class DateTimeInputImpl final : public TuiField<ui::DateTimeInputWidget>, private FieldOwner {
public:
    DateTimeInputImpl(Context& context, ui::DateMode mode, int offsetMinutes)
        : TuiField{context}, _mode{mode}, _offsetMinutes{offsetMinutes}, _field{&adopt(makeFieldView(*this, *this))} {}
    void setValue(std::optional<morph::time::Timestamp> const& value) override;
    void setOnChange(std::function<void(std::optional<morph::time::Timestamp>)> onChange) override;
    void setOnUnreadable(std::function<void(bool)> onUnreadable) override { _onUnreadable = std::move(onUnreadable); }
    /// Shows the value and reads typed text in @p pattern; ISO is always read too.
    void setPattern(std::string_view pattern) override;
    void settleEdit(bool keep) override;
    void startEdit(std::string_view text) override;
    void setCaption(std::string_view label, bool shown) override { showCaption(label, shown); }
    [[nodiscard]] bool wantsFocus() const override { return true; }
    [[nodiscard]] std::string probeText() const override;

protected:
    [[nodiscard]] ::core::tui::Size controlSize() const override;
    void paintControl(::core::tui::Canvas& canvas) override;

private:
    /// The text an instant shows as: in the pattern, else as `formatLocal` writes it.
    [[nodiscard]] std::string shownOf(morph::time::DateTime instant) const;
    /// The instant a text names: in the pattern or ISO, else as `parseLocal` reads it.
    [[nodiscard]] std::optional<morph::time::DateTime> instantOf(std::string_view text) const;
    void edited() override;
    void submitted() override;
    /// Enter commits what was typed and goes on outwards, to a grid cell's editor or a dialog's default. Text that
    /// names no instant keeps it here: there is nothing to commit, and the field marks it.
    [[nodiscard]] bool submits() const override { return !_field->text().empty() && !instantOf(_field->text()); }
    void left() override;
    [[nodiscard]] std::optional<::core::tui::EventResult> intercept(::core::tui::KeyEvent const& key) override;
    [[nodiscard]] std::string_view placeholder() const override { return {}; }
    [[nodiscard]] bool invalid() const override { return _invalid; }
    void step(std::chrono::minutes delta);
    void commitTyped();
    void commit(std::optional<morph::time::DateTime> value);
    /// Says whether the text the last edit ended in names no instant. The handler may destroy this widget.
    void tellUnreadable(bool unreadable) const;

    ui::DateMode _mode;
    int _offsetMinutes;
    std::string _pattern;
    ::core::tui::InputField* _field;
    std::optional<morph::time::DateTime> _committed;  ///< The instant last set or committed; none for an empty field.
    bool _invalid = false;
    std::function<void(std::optional<morph::time::Timestamp>)> _onChange;
    std::function<void(bool)> _onUnreadable;
};

/// FilePicker: a path field (a terminal has no file dialog), prompted `Open: ` or `Save: `. Enter reports a
/// non-empty path; so does the focus leaving, when the path differs from what was last set or picked. Whether the
/// file exists is for the application to check.
class FilePickerImpl final : public TuiField<ui::FilePickerWidget>, private FieldOwner {
public:
    FilePickerImpl(Context& context, ui::FilePickerMode mode)
        : TuiField{context}, _field{&adopt(makeFieldView(*this, *this))} {
        _field->setPrompt(mode == ui::FilePickerMode::Open ? "Open: " : "Save: ");
    }
    void setPath(std::string_view path) override;
    void setOnPicked(std::function<void(std::string)> onPicked) override;
    [[nodiscard]] bool wantsFocus() const override { return true; }
    [[nodiscard]] std::string probeText() const override;

protected:
    [[nodiscard]] ::core::tui::Size controlSize() const override;
    void paintControl(::core::tui::Canvas& canvas) override;

private:
    void edited() override {}
    void submitted() override;
    /// Enter picks what was typed, and stops here.
    [[nodiscard]] bool submits() const override { return true; }
    void left() override;
    [[nodiscard]] std::optional<::core::tui::EventResult> intercept(::core::tui::KeyEvent const& /*key*/) override {
        return std::nullopt;
    }
    [[nodiscard]] std::string_view placeholder() const override { return {}; }
    [[nodiscard]] bool invalid() const override { return false; }
    void pick();

    ::core::tui::InputField* _field;
    std::string _committed;  ///< The path last set or picked.
    std::function<void(std::string)> _onPicked;
};

/// ColorInput: a hex field that reads `#rrggbb` or `rrggbb`. Enter commits what was typed, and so does the focus
/// leaving after an edit; text that is not a colour is marked with a `!` and reported as nothing, and its message is
/// the field's description. Up and Down step through the swatches, each step a commit, so the swatches work as a
/// `select`'s options do; the name of the swatch the colour matches is drawn muted after the text.
class ColorInputImpl final : public TuiField<ui::ColorInputWidget>, private FieldOwner {
public:
    explicit ColorInputImpl(Context& context) : TuiField{context}, _field{&adopt(makeFieldView(*this, *this))} {}
    void setValue(std::string_view value) override;
    void setSwatches(std::vector<ui::ColorSwatch> const& swatches) override;
    void setOnChange(std::function<void(std::string)> onChange) override { _onChange = std::move(onChange); }
    void setOnCommit(std::function<void(std::string)> onCommit) override { _onCommit = std::move(onCommit); }
    void setOnUnreadable(std::function<void(bool)> onUnreadable) override { _onUnreadable = std::move(onUnreadable); }
    void setCaption(std::string_view label, bool shown) override { showCaption(label, shown); }
    [[nodiscard]] bool wantsFocus() const override { return true; }
    [[nodiscard]] std::string accessibleDescription() const override;
    [[nodiscard]] std::string probeText() const override;

protected:
    [[nodiscard]] ::core::tui::Size controlSize() const override;
    void paintControl(::core::tui::Canvas& canvas) override;

private:
    void edited() override;
    void submitted() override { commitTyped(); }
    /// Enter commits what was typed, and stops here.
    [[nodiscard]] bool submits() const override { return true; }
    void left() override;
    [[nodiscard]] std::optional<::core::tui::EventResult> intercept(::core::tui::KeyEvent const& key) override;
    [[nodiscard]] std::string_view placeholder() const override { return {}; }
    [[nodiscard]] bool invalid() const override { return _refused.has_value(); }
    /// Commits the typed text when it is a colour, else marks the field.
    void commitTyped();
    /// Shows @p colour, then reports it as a change and a commit.
    void commit(std::string colour);
    /// Says whether the text the last edit ended in names no colour. The handler may destroy this widget.
    void tellUnreadable(bool unreadable) const;
    /// Steps the colour @p delta swatches from the one it matches; from none, a step down is the last swatch and a
    /// step up the first.
    void stepSwatch(int delta);
    /// The swatch whose colour the typed text names, or null.
    [[nodiscard]] ui::ColorSwatch const* matching() const;

    ::core::tui::InputField* _field;
    std::vector<ui::ColorSwatch> _swatches;
    std::string _committed;  ///< The colour last set or committed.
    /// The text the user typed that is not a colour, until it is edited or replaced; an empty text is refused too.
    std::optional<std::string> _refused;
    std::function<void(std::string)> _onChange;
    std::function<void(std::string)> _onCommit;
    std::function<void(bool)> _onUnreadable;
};

}  // namespace morph::tui::detail
