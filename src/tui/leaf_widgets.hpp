// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <morph/ui/backend.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "tui/widget.hpp"

namespace morph::tui::detail {

/// Text: one row per line, styled by role.
class TextImpl final : public TuiField<ui::TextWidget> {
public:
    explicit TextImpl(Context& context) : TuiField{context} { adopt(makeView(*this)); }
    void setText(std::string_view text) override;
    void setRole(ui::TextRole role) override;
    void setSpans(std::vector<ui::TextSpan> const& spans) override;
    /// Places each line within the text's width. A table gives a text that has an alignment of its own the whole
    /// column, so its lines are placed here rather than the text as a whole.
    void setAlign(ui::TextAlign align) override;
    [[nodiscard]] bool placedAcrossColumn() const override { return !_align.has_value(); }
    /// A text is not described; the mount never asks.
    void setDescription(std::string_view description) override;
    void setCaptionHint(std::string_view hint) override;
    /// The tone is the text's colour; the role keeps its weight.
    void setTone(ui::Tone tone) override;
    [[nodiscard]] std::string probeText() const override { return _text; }
    /// How a line wider than the text is cut.
    enum class Elision : std::uint8_t {
        None,     ///< Cut at the edge with no mark.
        OneLine,  ///< Drawn on one line, a line break read as a space, ending in an ellipsis where it is cut.
        PerLine,  ///< Each line ends in an ellipsis in its last cell where it is cut.
    };
    /// Sets how a line wider than the text is cut. A table sets `OneLine` for a column that does not wrap, and
    /// `PerLine` for one that does: the terminal cannot wrap, so a text cut at its column says so. A mono text is
    /// always cut with an ellipsis on each line: an identifier is never broken across rows.
    void setElided(Elision elision);
    /// As `setElided`, `OneLine` for true and `None` for false.
    void setElided(bool elided) { setElided(elided ? Elision::OneLine : Elision::None); }
    /// The narrowest width that breaks no word: the widest run of non-blank characters of the text, and for a
    /// required text the room of its mark after it; a mono text's natural width.
    [[nodiscard]] int leastWidth() const;

protected:
    [[nodiscard]] ::core::tui::Size controlSize() const override;
    void paintControl(::core::tui::Canvas& canvas) override;

private:
    // The characters shown: the text, or the runs joined.
    std::string _text;
    // The runs, while the text has spans; empty for a plain text.
    std::vector<ui::TextSpan> _runs;
    ui::TextRole _role = ui::TextRole::Normal;
    std::optional<ui::TextAlign> _align;
    ui::Tone _tone = ui::Tone::Neutral;
    Elision _elision = Elision::None;
};

/// Button: `[ label ]`, activated by Enter, Space or a click; a list item draws ` label` across its whole slot. A list
/// item with content draws it in place of the label, a column across every row of its slot over the line style the
/// label would have, which the content's cells keep, and a click on any row activates it.
class ButtonImpl final : public TuiWidget<ui::ButtonWidget, ContainerBase> {
public:
    explicit ButtonImpl(Context& context) : TuiWidget{context} { adopt(makeView(*this)); }
    ~ButtonImpl() override;
    ButtonImpl(ButtonImpl const&) = delete;
    ButtonImpl& operator=(ButtonImpl const&) = delete;
    ButtonImpl(ButtonImpl&&) = delete;
    ButtonImpl& operator=(ButtonImpl&&) = delete;
    /// The content, a vertical stack, made and attached the first time it is asked for.
    ui::ContainerWidget& content() override;
    [[nodiscard]] std::vector<::core::tui::Rect> childAreas(::core::tui::Size size) const override;
    void click(::core::tui::Point cell) override;
    [[nodiscard]] bool actsAt(::core::tui::Point cell) const override;
    void setLabel(std::string_view label) override;
    void setOnClick(ui::Action onClick) override;
    void setEmphasis(ui::ButtonEmphasis emphasis) override;
    void setIcon(std::string_view icon) override;
    /// Keeps the name, which an icon-only button with no glyph draws as its caption.
    void setAccessibleName(std::string_view name) override;
    void setStyle(ui::ButtonStyle style) override;
    void setSelected(bool selected) override;
    /// A cell has no corners, so only `square` draws anything: a square push button drops the spaces inside its
    /// brackets, as a small one does.
    void setShape(ui::ControlShape shape) override;
    /// A small push button drops the spaces inside its brackets.
    void setSize(ui::ButtonSize size) override;
    /// Every face of a terminal is monospace, so a mono caption draws nothing new.
    void setMono(bool mono) override { static_cast<void>(mono); }
    /// A weight of 600 or more draws the caption bold, and a lighter one plain, whatever the emphasis.
    void setWeight(int weight) override;
    [[nodiscard]] bool wantsFocus() const override { return true; }
    [[nodiscard]] std::string probeText() const override { return _label; }
    /// A push button keeps its label's width; a list item fills its slot.
    [[nodiscard]] bool placedAcrossColumn() const override { return _style == ui::ButtonStyle::Push; }
    void paint(::core::tui::Canvas& canvas) override;
    [[nodiscard]] ::core::tui::EventResult key(::core::tui::KeyEvent const& key) override;
    void activate() override;

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override;
    /// A push button is not narrowed below its label, which the user reads to act; a list item, which fills its slot,
    /// has no minimum.
    [[nodiscard]] int measureContentMinimum() const override {
        return _style == ui::ButtonStyle::Push ? naturalSize().width : 0;
    }

private:
    // The caption drawn: a framework icon's glyph before the label; any other icon stays undrawn, as text.
    [[nodiscard]] std::string caption() const;
    std::string _label;
    std::string _icon;
    ui::Action _onClick;
    ui::ButtonEmphasis _emphasis = ui::ButtonEmphasis::Normal;
    ui::ButtonStyle _style = ui::ButtonStyle::Push;
    ui::ButtonSize _size = ui::ButtonSize::Normal;
    bool _square = false;
    bool _selected = false;
    // Set by `setWeight`: whether the caption is bold, over the emphasis's own.
    std::optional<bool> _bold;
    std::unique_ptr<ContainerBase> _content;
};

/// Checkbox: `[x] label`; Enter, Space or a click flips it and reports the new state.
class CheckboxImpl final : public TuiField<ui::CheckboxWidget> {
public:
    explicit CheckboxImpl(Context& context) : TuiField{context} { adopt(makeView(*this)); }
    void setLabel(std::string_view label) override;
    void setChecked(bool checked) override;
    void setOnToggle(std::function<void(bool)> onToggle) override;
    [[nodiscard]] bool wantsFocus() const override { return true; }
    [[nodiscard]] std::string probeText() const override { return _label; }
    [[nodiscard]] bool placedAcrossColumn() const override { return true; }
    [[nodiscard]] bool actsAt(::core::tui::Point cell) const override;
    [[nodiscard]] ::core::tui::EventResult key(::core::tui::KeyEvent const& key) override;
    void activate() override;

protected:
    [[nodiscard]] ::core::tui::Size controlSize() const override;
    void paintControl(::core::tui::Canvas& canvas) override;

private:
    std::string _label;
    bool _checked = false;
    std::function<void(bool)> _onToggle;
};

/// Spacer: empty; in a stack a Content-sized spacer stretches.
class SpacerImpl final : public TuiWidget<ui::SpacerWidget> {
public:
    explicit SpacerImpl(Context& context) : TuiWidget{context} { adopt(makeView(*this)); }
    [[nodiscard]] bool expandsByDefault() const override { return true; }

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override { return {.width = 0, .height = 0}; }
};

/// Busy: a spinner and its label while active, nothing at all otherwise. Each `Context::animationFrame` draws the
/// next spinner frame; the frontend advances it on a timer while `Context::activeBusy` counts an active Busy the user
/// could see.
class BusyImpl final : public TuiWidget<ui::BusyWidget> {
public:
    explicit BusyImpl(Context& context) : TuiWidget{context} { adopt(makeView(*this)); }
    /// @brief Leaves the active Busy widgets.
    ~BusyImpl() override;
    BusyImpl(BusyImpl const&) = delete;
    BusyImpl& operator=(BusyImpl const&) = delete;
    BusyImpl(BusyImpl&&) = delete;
    BusyImpl& operator=(BusyImpl&&) = delete;

    void setActive(bool active) override;
    void setLabel(std::string_view label) override;
    [[nodiscard]] std::string probeText() const override { return _label; }
    void paint(::core::tui::Canvas& canvas) override;

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override;

private:
    bool _active = false;
    std::string _label;
};

/// Slider: `[====|----] value`, the value as its text when it has one. Left and Right move by one step, Home and End
/// to the ends. A press on the track moves to the value at that cell, to the nearest step, and while the press lasts
/// the value follows the pointer along the track, held at either end past it; a press elsewhere moves nothing. Each
/// move reports the new value once it changed; a key step is a finished move and reports the commit too, and a drag
/// reports the commit when the press ends. No setter reports.
class SliderImpl final : public TuiField<ui::SliderWidget> {
public:
    explicit SliderImpl(Context& context) : TuiField{context} { adopt(makeView(*this)); }
    void setRange(std::int64_t minimum, std::int64_t maximum, std::int64_t step) override;
    void setValue(std::int64_t value) override;
    void setValueText(std::string_view text) override;
    void setOnChange(std::function<void(std::int64_t)> onChange) override;
    void setOnCommit(std::function<void(std::int64_t)> onCommit) override;
    [[nodiscard]] bool wantsFocus() const override { return true; }
    /// The text beside the track: the value text, or the number.
    [[nodiscard]] std::string probeText() const override;
    /// The value text, then what every field's description holds.
    [[nodiscard]] std::string accessibleDescription() const override;
    [[nodiscard]] ::core::tui::EventResult key(::core::tui::KeyEvent const& key) override;
    void pressAt(::core::tui::Point cell) override;
    void dragTo(::core::tui::Point cell) override;
    [[nodiscard]] bool pressEnded() override;

protected:
    /// 24 cells, or as many as leave a long value text a track of at least eight.
    [[nodiscard]] ::core::tui::Size controlSize() const override;
    void paintControl(::core::tui::Canvas& canvas) override;

private:
    /// The value at track cell @p position (0-based, held to the track), to the nearest step from the minimum.
    [[nodiscard]] std::int64_t valueAt(int position) const;
    /// The value one step above the current one, or the maximum when that is closer.
    [[nodiscard]] std::int64_t stepAbove() const;
    /// The value one step below the current one, or the minimum when that is closer.
    [[nodiscard]] std::int64_t stepBelow() const;
    /// The track cell of the current value, among @p cells.
    [[nodiscard]] int knobCell(int cells) const;
    /// Moves to @p value and reports the change; a @p finished move reports the commit too.
    void moveTo(std::int64_t value, bool finished);

    std::int64_t _minimum = 0;
    std::int64_t _maximum = 100;
    std::int64_t _step = 1;
    std::int64_t _value = 0;
    std::string _valueText;
    int _track = 0;           ///< How many cells the track had in the last frame.
    bool _following = false;  ///< Whether the press that lasts began on the track.
    bool _moved = false;      ///< Whether the press that lasts moved the value.
    std::function<void(std::int64_t)> _onChange;
    std::function<void(std::int64_t)> _onCommit;
};

}  // namespace morph::tui::detail
