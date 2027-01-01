// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <core/tui/Canvas.hpp>
#include <core/tui/InputEvent.hpp>
#include <core/tui/Rect.hpp>
#include <cstddef>
#include <functional>
#include <memory>
#include <morph/ui/backend.hpp>
#include <morph/ui/image_regions.hpp>
#include <morph/ui/view.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "tui/widget.hpp"

namespace morph::tui::detail {

/// The theme's style for @p tone: info, success, warning, error, or normal text for a neutral tone.

/// Banner: one row in its tone, `text`, then `[ action ]` when it has an action label and `[x]` when dismissible.
/// It takes the focus when it has either. Enter or Space, or a click on the action, calls `onAction`; Esc or Delete,
/// or a click on `[x]`, calls `onDismiss` and leaves the banner shown.
class BannerImpl final : public TuiWidget<ui::BannerWidget> {
public:
    explicit BannerImpl(Context& context) : TuiWidget{context} { adopt(makeView(*this)); }
    void setTone(ui::Tone tone) override;
    void setText(std::string_view text) override;
    void setSpans(std::vector<ui::TextSpan> const& spans) override;
    void setActionLabel(std::string_view label) override;
    void setOnAction(ui::Action onAction) override { _onAction = std::move(onAction); }
    void setDismissible(bool dismissible) override;
    void setOnDismiss(ui::Action onDismiss) override { _onDismiss = std::move(onDismiss); }
    void setActionStyle(ui::BannerActionStyle style, bool stretch) override;
    [[nodiscard]] bool wantsFocus() const override { return !_actionLabel.empty() || _dismissible; }
    [[nodiscard]] std::string probeText() const override { return _text; }
    void paint(::core::tui::Canvas& canvas) override;
    [[nodiscard]] ::core::tui::EventResult key(::core::tui::KeyEvent const& key) override;
    void activate() override;
    void click(::core::tui::Point cell) override;
    /// Calls `onDismiss` when the banner is dismissible, as Esc does.
    void dismiss();

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override;

private:
    /// Where the action and the dismissal show: the action's first cell and width, or none, and the dismissal's
    /// first column on the first row.
    struct Controls {
        std::optional<int> action;
        int actionRow = 0;
        int actionWidth = 0;
        std::optional<int> dismissal;
    };
    [[nodiscard]] Controls controls() const;

    ui::Tone _tone = ui::Tone::Neutral;
    // The characters shown: the message, or the runs joined.
    std::string _text;
    // The runs, while the message has spans; empty for a plain message.
    std::vector<ui::TextSpan> _runs;
    std::string _actionLabel;
    ui::BannerActionStyle _actionStyle = ui::BannerActionStyle::Ghost;
    bool _actionStretch = false;
    bool _dismissible = false;
    ui::Action _onAction;
    ui::Action _onDismiss;
};

/// Toast: one row in its tone, in flow where it is mounted. The terminal has no floating/overlay concept and no
/// per-widget timer to dismiss it on, so `show` only replaces the shown text and tone; an application wanting it
/// to disappear again calls `setVisible(false)` itself.
class ToastImpl final : public TuiWidget<ui::ToastWidget> {
public:
    explicit ToastImpl(Context& context) : TuiWidget{context} { adopt(makeView(*this)); }
    void show(std::string_view text, ui::Tone tone) override;
    [[nodiscard]] std::string probeText() const override { return _text; }
    void paint(::core::tui::Canvas& canvas) override;

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override;

private:
    ui::Tone _tone = ui::Tone::Neutral;
    std::string _text;
};

/// Badge: `[text]` in its tone. A terminal has no icon map: a framework icon is drawn as its glyph before the text,
/// and any other is kept and not drawn. A removable badge draws `[text ×]`, takes the focus, and is removed by
/// Delete, Backspace, Enter or Space while it holds the focus, or by a click on its `×`; a click elsewhere on it only
/// focuses it.
class BadgeImpl final : public TuiWidget<ui::BadgeWidget> {
public:
    explicit BadgeImpl(Context& context) : TuiWidget{context} { adopt(makeView(*this)); }
    void setTone(ui::Tone tone) override;
    void setText(std::string_view text) override;
    void setIcon(std::string_view icon) override { assign(_icon, icon); }
    void setOnRemove(ui::Action onRemove, std::string_view label) override;
    /// An outline badge is drawn in parentheses, a filled one in brackets.
    void setStyle(ui::BadgeStyle style) override { assign(_style, style); }
    /// A cell has no corners, so a shape draws nothing.
    void setShape(ui::ControlShape shape) override { static_cast<void>(shape); }
    /// Every face of a terminal is monospace, so a mono label draws nothing new.
    void setMono(bool mono) override { static_cast<void>(mono); }
    [[nodiscard]] std::string probeText() const override { return _text; }
    [[nodiscard]] bool placedAcrossColumn() const override { return true; }
    [[nodiscard]] bool wantsFocus() const override { return static_cast<bool>(_onRemove); }
    /// Whether the caption is cut with an ellipsis where the badge is narrower than its natural width, so that the
    /// closing bracket stays in its last cell; a table sets it on the badge cells it places.
    void setElided(bool elided);
    void paint(::core::tui::Canvas& canvas) override;
    [[nodiscard]] ::core::tui::EventResult key(::core::tui::KeyEvent const& key) override;
    void activate() override;
    void click(::core::tui::Point cell) override;

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override;
    [[nodiscard]] int measureContentMinimum() const override { return naturalSize().width; }

private:
    [[nodiscard]] std::string caption() const;
    // The caption as drawn in @p width cells: all of it, or while elided what the brackets and the remove control
    // leave room for.
    [[nodiscard]] std::string shownCaption(int width) const;
    /// Runs the remove handler, which may destroy this badge.
    void remove();
    ui::Tone _tone = ui::Tone::Neutral;
    std::string _text;
    std::string _icon;
    ui::Action _onRemove;
    ui::BadgeStyle _style = ui::BadgeStyle::Filled;
    bool _elided = false;
    // The width of the caption as last drawn, where the remove control is hit-tested.
    int _shownWidth = 0;
};

/// Image: a terminal draws no pixels, so it draws `[image: alt]` (muted `[loading: alt]` while the picture is on its
/// way, `[image failed: alt (reason)]` when it is not coming), then, once the picture is ready, its regions as a list
/// of buttons, one a row: `[label]`, with `*` before the selected one and `>` before the one the cursor is on. Up and
/// Down move the cursor a row, Left and Right do the same, Home and End go to the first and the last region; Enter or
/// Space, or a click on a row, reports its region, and on the first row, or with no regions, reports `onClick`. It
/// takes the focus when it has a handler.
class ImageImpl final : public TuiWidget<ui::ImageWidget> {
public:
    explicit ImageImpl(Context& context) : TuiWidget{context} { adopt(makeView(*this)); }
    void setSource(ui::ImageSource const& source) override;
    void setAlt(std::string_view alt) override;
    /// A cell has no pixels to fit, so a fit draws nothing.
    void setFit(ui::ImageFit fit) override { static_cast<void>(fit); }
    /// A cell has no pixels to scale, so a scale draws nothing.
    void setScale(double scale) override { static_cast<void>(scale); }
    void setRegions(std::vector<ui::ImageRegion> const& regions) override;
    void setSelectedRegion(std::string_view regionId) override;
    void setOnRegion(std::function<void(std::string)> onRegion) override { _onRegion = std::move(onRegion); }
    void setOnRegionHover(std::function<void(std::optional<std::string>)> onRegionHover) override {
        _onRegionHover = std::move(onRegionHover);
    }
    void setOnClick(ui::Action onClick) override { _onClick = std::move(onClick); }
    [[nodiscard]] bool wantsFocus() const override {
        return static_cast<bool>(_onRegion) || static_cast<bool>(_onRegionHover) || static_cast<bool>(_onClick);
    }
    void focusMoved(bool focused) override;
    [[nodiscard]] std::string probeText() const override { return _alt; }
    void paint(::core::tui::Canvas& canvas) override;
    /// The row of the region the cursor is on.
    [[nodiscard]] std::optional<int> focusRow() const override {
        std::optional<std::size_t> const current = _cursor.current();
        return current ? std::optional{static_cast<int>(*current) + 1} : std::nullopt;
    }
    [[nodiscard]] ::core::tui::EventResult key(::core::tui::KeyEvent const& key) override;
    void activate() override;
    void click(::core::tui::Point cell) override;

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override;

private:
    /// The first row: what stands for the picture.
    [[nodiscard]] std::string headline() const;
    /// The row of region @p index, marked when the cursor is on it (@p under).
    [[nodiscard]] std::string regionRow(std::size_t index, bool under) const;
    /// Whether the regions are drawn: the picture is ready.
    [[nodiscard]] bool regionsShown() const noexcept { return _source.state == ui::ImageSource::State::Ready; }
    /// Goes to the region at @p index, as a click on its row does, and reports it through `onRegion`; the handler may
    /// destroy this widget.
    void press(std::size_t index);
    /// Reports the region the cursor came to or left through `onRegionHover`; the handler may destroy this widget.
    void tellNear();

    ui::ImageSource _source;
    std::string _alt;
    std::string _selected;
    ui::ImageRegionCursor _cursor;
    std::function<void(std::string)> _onRegion;
    std::function<void(std::optional<std::string>)> _onRegionHover;
    ui::Action _onClick;
    // Expires with the widget, which a handler may destroy between two reports.
    std::shared_ptr<bool> _alive = std::make_shared<bool>(true);
};

/// Progress: a bar of `#` over `.` and the percentage, or `<=>` for an indeterminate one, then the label.
class ProgressImpl final : public TuiWidget<ui::ProgressWidget> {
public:
    explicit ProgressImpl(Context& context) : TuiWidget{context} { adopt(makeView(*this)); }
    void setValue(std::optional<double> value) override;
    void setLabel(std::string_view label) override;
    [[nodiscard]] std::string probeText() const override { return _label; }
    void paint(::core::tui::Canvas& canvas) override;

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override;

private:
    std::optional<double> _value;
    std::string _label;
};

/// Steps: one row per step, its state as `[ ]` pending, `[>]` active, `[x]` done or `[!]` failed, the current one
/// accented; a step's detail follows its label in brackets, muted, and is left out of a row too narrow for it.
/// Unlabelled, the marks sit in one row joined by `─` that fills the width.
class StepsImpl final : public TuiWidget<ui::StepsWidget> {
public:
    explicit StepsImpl(Context& context) : TuiWidget{context} { adopt(makeView(*this)); }
    void setSteps(std::vector<ui::Step> const& steps) override;
    void setCurrent(std::optional<std::size_t> index) override;
    void setLabelled(bool labelled) override;
    /// The current step's label.
    [[nodiscard]] std::string probeText() const override;
    void paint(::core::tui::Canvas& canvas) override;

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override;

private:
    std::vector<ui::Step> _steps;
    std::optional<std::size_t> _current;
    bool _labelled = true;
};

/// Chart: points and bars plotted in character cells. A gutter at the left holds the reference lines' labels when
/// there are no ticks and three or more lines label the axis, else the ticks'; each line is a row of `─`, `╌` or `┄`
/// in its tone. A point is its series' glyph (`●`, `■`, `▲`, `◆`) in the series colour, a marked one `✕` in its tone
/// with its note after it, a clipped one `△` or `▽` on the edge row. Points are not joined: a cell is twice as tall as
/// it is wide, so box characters between cells would draw slopes that are not there. A `Bars` series is a run of block
/// characters per position (`█`, and `▁` to `▇` for a partial end cell), drawn before the lines, which leave the cells
/// a bar covers alone; stacked bars stand on one another, a histogram's bins span their edges' columns, and a box is
/// `▒` between its quartiles with its median `━` and whiskers `│` out to `┬` and `┴`, all in the same layer as bars.
/// A band shades its rows `░` in its tone under everything, its label at the left of its top row;
/// an x line is a column of `│`, `╎` or `┆` drawn with the lines, its label on the top row beside it. Below the plot,
/// the horizontal axis's ticks and the points' labels and, for two or more series, the legend. Smaller than 20 by 5
/// cells, it shows its summary, muted, in place of the plot.
class ChartImpl final : public TuiWidget<ui::ChartWidget> {
public:
    explicit ChartImpl(Context& context) : TuiWidget{context} { adopt(makeView(*this)); }
    void setData(ui::ChartData const& data) override;
    [[nodiscard]] std::string probeText() const override { return _data.summary; }
    void paint(::core::tui::Canvas& canvas) override;

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override;

private:
    /// The plot area: where a value and a position land, in cells.
    struct Plot {
        int top = 0;
        int left = 0;
        int rows = 0;
        int columns = 0;
        [[nodiscard]] int rowOf(ui::ChartData const& data, double value) const;
        [[nodiscard]] int columnOf(ui::ChartData const& data, double position) const;
    };
    /// The cells the `Bars` series cover and the marks beyond their tips.
    struct BarLayout;
    [[nodiscard]] BarLayout barLayout(::core::tui::Theme const& theme, Plot const& plot) const;
    /// Adds the cells and marks of a stacked chart's bars, @p width columns each, from the baseline's @p boundary.
    void stackLayout(BarLayout& layout, ::core::tui::Theme const& theme, Plot const& plot, int boundary,
                     int width) const;
    /// Adds the cells and marks of the boxes, @p width columns each.
    void boxLayout(BarLayout& layout, ::core::tui::Theme const& theme, Plot const& plot, int width) const;
    void paintSummary(::core::tui::Canvas& canvas) const;
    void paintBands(::core::tui::Canvas& canvas, Plot const& plot) const;
    void paintLines(::core::tui::Canvas& canvas, Plot const& plot, bool byLines, BarLayout const& bars) const;
    void paintBarMarks(::core::tui::Canvas& canvas, Plot const& plot, BarLayout const& bars) const;
    void paintPoints(::core::tui::Canvas& canvas, Plot const& plot, bool marked) const;
    void paintBelow(::core::tui::Canvas& canvas, Plot const& plot) const;

    ui::ChartData _data;
};

/// Key-value: one row per pair, the captions padded to the widest, then the values.
class KeyValueImpl final : public TuiWidget<ui::KeyValueWidget> {
public:
    explicit KeyValueImpl(Context& context) : TuiWidget{context} { adopt(makeView(*this)); }
    void setItems(std::vector<ui::KeyValueItem> const& items) override;
    void setCaptionPlacement(ui::CaptionPlacement placement) override;
    void setCaptionWidth(int units) override;
    [[nodiscard]] std::string probeText() const override;
    void paint(::core::tui::Canvas& canvas) override;

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override;

private:
    [[nodiscard]] int captionWidth() const;

    std::vector<ui::KeyValueItem> _items;
    ui::CaptionPlacement _captions = ui::CaptionPlacement::Beside;
    std::optional<int> _captionWidth;
};

/// Empty state: the title in bold, the explanation muted, then `[ action ]` when it has an action label, which takes
/// the focus; Enter or Space, or a click on it, calls `onAction`. The icon is kept and not drawn.
class EmptyStateImpl final : public TuiWidget<ui::EmptyStateWidget> {
public:
    explicit EmptyStateImpl(Context& context) : TuiWidget{context} { adopt(makeView(*this)); }
    void setTitle(std::string_view title) override;
    void setText(std::string_view text) override;
    void setIcon(std::string_view icon) override { _icon = std::string{icon}; }
    void setActionLabel(std::string_view label) override;
    void setOnAction(ui::Action onAction) override { _onAction = std::move(onAction); }
    [[nodiscard]] bool wantsFocus() const override { return !_actionLabel.empty(); }
    [[nodiscard]] std::string probeText() const override { return _title; }
    void paint(::core::tui::Canvas& canvas) override;
    [[nodiscard]] ::core::tui::EventResult key(::core::tui::KeyEvent const& key) override;
    void activate() override;
    void click(::core::tui::Point cell) override;

protected:
    [[nodiscard]] ::core::tui::Size measureNatural() const override;

private:
    [[nodiscard]] int actionRow() const;

    std::string _title;
    std::string _text;
    std::string _icon;
    std::string _actionLabel;
    ui::Action _onAction;
};

}  // namespace morph::tui::detail
