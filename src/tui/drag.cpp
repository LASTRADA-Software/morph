// SPDX-License-Identifier: Apache-2.0

#include "tui/drag.hpp"

#include <core/tui/Box.hpp>
#include <core/tui/Canvas.hpp>
#include <core/tui/Component.hpp>
#include <core/tui/KeyCode.hpp>
#include <core/tui/Screen.hpp>
#include <core/tui/Theme.hpp>
#include <cstdlib>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "tui/widget.hpp"

namespace morph::tui::detail {

namespace {

/// Cells the pointer travels from the press before the press becomes a drag.
constexpr int kDragThreshold = 1;
/// Columns between the pointer and the label.
constexpr int kLabelOffset = 2;

std::string keyText(ui::Key const& key) {
    return std::visit(
        [](auto const& value) -> std::string {
            if constexpr (std::is_same_v<std::decay_t<decltype(value)>, std::string>) {
                return value;
            } else {
                return std::to_string(value);
            }
        },
        key);
}

}  // namespace

// The label and the outline are drawn, but are not there for hit-testing: each empties the screen bounds core::tui
// gives it for the frame as it renders. Hit-testing finds overlays first, so otherwise a wheel or a press during the
// drag would land on them instead of on the widget under them, a drop would look for its target in them, and
// core::tui's hover state would keep a pointer to a component the backend owns.

/// The label that follows the pointer: the source's first line of text, or its key.
class DragController::Label final : public ::core::tui::Component {
public:
    void setText(std::string text) { _text = std::move(text); }
    void render(::core::tui::Canvas& canvas) override {
        setScreenBounds({});
        canvas.putString(0, 0, _text, canvas.theme().listItemSelected);
    }
    [[nodiscard]] ::core::tui::Size preferredSize() const override {
        return {.width = displayWidth(_text), .height = 1};
    }

private:
    std::string _text;
};

/// The outline around the drop target, an overlay so that the target's children cannot paint over it. It spans the
/// viewport and draws the box where the target was drawn in this frame, read as it renders, after the tree: the
/// outline stays on the target when the target moves during the drag.
class DragController::Outline final : public ::core::tui::Component {
public:
    explicit Outline(DragController const& drag) : _drag{&drag} {}
    void render(::core::tui::Canvas& canvas) override {
        auto const origin = screenBounds().position();
        setScreenBounds({});
        auto const* const target = _drag->_target;
        if (target == nullptr || !reachable(*target)) {
            return;
        }
        auto const bounds = target->view().screenBounds();
        if (bounds.empty()) {
            return;
        }
        auto const local = bounds.offset(-origin.x, -origin.y);
        auto const style = canvas.theme().textAccent;
        if (_drag->_position == ui::DropPosition::Into) {
            canvas.drawBox(local, ::core::tui::BorderStyle::Double, style);
            return;
        }
        // An insertion line on the edge the drop lands beside, across the list's axis.
        bool const before = _drag->_position == ui::DropPosition::Before;
        bool const vertical = target->listAxis().value_or(ui::Axis::Vertical) == ui::Axis::Vertical;
        // An edge a scroll cuts off has no line: one on the last row in view would mark a place inside the target.
        auto const cut = target->drawShift();
        auto const whole = target->view().area().size();
        int const hiddenBefore = vertical ? cut.y : cut.x;
        int const hiddenAfter = vertical ? whole.height - cut.y - bounds.height : whole.width - cut.x - bounds.width;
        if ((before ? hiddenBefore : hiddenAfter) > 0) {
            return;
        }
        if (vertical) {
            std::string line;
            for (int column = 0; column < local.width; ++column) {
                line += "\xe2\x94\x81";
            }
            canvas.putString(before ? local.y : local.y + local.height - 1, local.x, line, style);
        } else {
            int const column = before ? local.x : local.x + local.width - 1;
            for (int row = 0; row < local.height; ++row) {
                canvas.putString(local.y + row, column, "\xe2\x94\x83", style);
            }
        }
    }
    /// From the screen's corner to the viewport's far one; core::tui clips an overlay to the viewport.
    [[nodiscard]] ::core::tui::Size preferredSize() const override {
        auto const area = _drag->_context->screen->viewportArea();
        return {.width = area.x + area.width, .height = area.y + area.height};
    }

private:
    DragController const* _drag;
};

DragController::DragController(Context& context)
    : _context{&context}, _label{std::make_unique<Label>()}, _outline{std::make_unique<Outline>(*this)} {}

DragController::~DragController() { cancel(); }

void DragController::press(WidgetBase& source, ui::Key key, ::core::tui::Point point) {
    cancel();
    _source = &source;
    _key = std::move(key);
    _pressedAt = point;
}

void DragController::move(::core::tui::Point point) {
    if (_source == nullptr) {
        return;
    }
    if (!reachable(*_source)) {
        cancel();
        return;
    }
    if (!_dragging) {
        if (std::abs(point.x - _pressedAt.x) + std::abs(point.y - _pressedAt.y) < kDragThreshold) {
            return;
        }
        start();
    }
    _context->screen->showOverlay(*_label, {.x = point.x + kLabelOffset, .y = point.y});
    auto* const target = findTarget(point);
    if (_source != nullptr) {
        setTarget(target, target != nullptr ? positionAt(*target, point) : ui::DropPosition::Into);
    }
}

bool DragController::release(::core::tui::Point point) {
    if (_source == nullptr) {
        return false;
    }
    bool const dragged = _dragging;
    if (!dragged || !_key || !reachable(*_source)) {
        cancel();
        return dragged;
    }
    auto key = *_key;
    auto* const target = findTarget(point);
    bool const live = _source != nullptr;
    ui::DropPosition const position = target != nullptr ? positionAt(*target, point) : ui::DropPosition::Into;
    cancel();
    // Last, after the overlays are gone: the handler may destroy the target, the source or anything else.
    if (live && target != nullptr) {
        target->drop(std::move(key), position);
    }
    return true;
}

void DragController::cancel() {
    auto& screen = *_context->screen;
    screen.hideOverlay(*_label);
    screen.hideOverlay(*_outline);
    _source = nullptr;
    _target = nullptr;
    _key.reset();
    _dragging = false;
}

void DragController::keyChanged(WidgetBase const& widget, std::optional<ui::Key> const& key) {
    if (&widget != _source) {
        return;
    }
    if (key) {
        _key = key;
        return;
    }
    _context->endPress();
}

void DragController::forget(WidgetBase const& widget) {
    if (&widget == _source) {
        cancel();
    } else if (&widget == _target) {
        setTarget(nullptr, ui::DropPosition::Into);
    }
}

bool DragController::reachable(WidgetBase const& widget) { return widget.actionable() && !widget.blockedByDialog(); }

// The candidates are gathered before any predicate runs and are watched while they run: a predicate may destroy any
// of them, the source included, and `Context::forget` then sets the entry to null. The key is a copy, as ending the
// gesture resets `_key`.
WidgetBase* DragController::findTarget(::core::tui::Point point) {
    if (_source == nullptr || !_key) {
        return nullptr;
    }
    auto const key = *_key;
    std::vector<WidgetBase*> candidates;
    for (auto const* node = _context->screen->componentAt(point.y, point.x); node != nullptr; node = node->parent()) {
        auto* const widget = _context->ownerOf(node);
        if (widget != nullptr && widget != _source) {
            candidates.push_back(widget);
        }
    }
    for (auto& candidate : candidates) {
        _context->watches.push_back(&candidate);
    }
    WidgetBase* found = nullptr;
    for (auto const& candidate : candidates) {
        if (candidate == nullptr || !candidate->isDropTarget() || !reachable(*candidate)) {
            continue;
        }
        bool const accepted = candidate->accepts(key);
        if (accepted && candidate != nullptr) {
            found = candidate;
            break;
        }
    }
    for (auto& candidate : candidates) {
        std::erase(_context->watches, &candidate);
    }
    return _source != nullptr ? found : nullptr;
}

void DragController::setTarget(WidgetBase* target, ui::DropPosition position) {
    if (target != _target || position != _position) {
        _target = target;
        _position = position;
        _context->screen->invalidate();
    }
}

ui::DropPosition DragController::positionAt(WidgetBase const& target, ::core::tui::Point point) {
    auto const& positions = target.dropPositions();
    if (positions.intoOnly()) {
        return ui::DropPosition::Into;
    }
    // Measured on the whole target: the bounds are only the part of it a scroll shows.
    auto const drawn = target.view().screenBounds();
    auto const cut = target.drawShift();
    auto const bounds = ::core::tui::Rect{.x = drawn.x - cut.x,
                                          .y = drawn.y - cut.y,
                                          .width = std::max(drawn.width, target.view().area().width),
                                          .height = std::max(drawn.height, target.view().area().height)};
    bool const across = target.listAxis().value_or(ui::Axis::Vertical) == ui::Axis::Horizontal;
    int const extent = across ? bounds.width : bounds.height;
    if (extent <= 0) {
        return ui::DropPosition::Into;
    }
    int const offset = across ? point.x - bounds.x : point.y - bounds.y;
    if (extent == 1) {
        // One cell along the list's axis has no first and last part, so it is split across it: the leading half is
        // before, the trailing half after, and into keeps the middle where it is taken.
        int const crossExtent = across ? bounds.height : bounds.width;
        int const crossOffset = across ? point.y - bounds.y : point.x - bounds.x;
        if (crossExtent <= 0) {
            return ui::DropPosition::Into;
        }
        return ui::dropPositionAt(positions,
                                  (static_cast<double>(crossOffset) + 0.5) / static_cast<double>(crossExtent));
    }
    // The leading edge of the cell the pointer is in decides before, and its trailing edge after, so the first cell
    // of a target can be before and the last can be after whatever the target's size.
    auto const size = static_cast<double>(extent);
    if (ui::dropPositionAt(positions, static_cast<double>(offset) / size) == ui::DropPosition::Before) {
        return ui::DropPosition::Before;
    }
    if (ui::dropPositionAt(positions, static_cast<double>(offset + 1) / size) == ui::DropPosition::After) {
        return ui::DropPosition::After;
    }
    return ui::dropPositionAt(positions, (static_cast<double>(offset) + 0.5) / size);
}

// The outline is shown first, so the label, shown after it, is drawn over it.
void DragController::start() {
    _dragging = true;
    _label->setText("[" + labelText() + "]");
    _context->screen->showOverlay(*_outline, {});
}

// Depth first, the source before what it holds: a card that is a column of a title and a detail shows its title. Each
// text is held while its first line is read, as `splitLines` returns views into it.
std::string DragController::labelText() const {
    std::vector<WidgetBase const*> pending{_source};
    while (!pending.empty()) {
        auto const* const widget = pending.back();
        pending.pop_back();
        if (widget != _source && !widget->shown()) {
            continue;
        }
        auto const text = widget->probeText();
        if (auto const line = splitLines(text).front(); !line.empty()) {
            return std::string{line};
        }
        if (auto const* const container = dynamic_cast<ContainerBase const*>(widget)) {
            auto const children = container->children();
            pending.insert(pending.end(), children.rbegin(), children.rend());
        }
    }
    return _key ? keyText(*_key) : std::string{};
}

// The capture is the source's view while it drags; released here, the moves and the release that follow are
// hit-tested and belong to no press.
bool endDrag(Context& context) {
    if (!context.drag->dragging()) {
        return false;
    }
    auto& screen = *context.screen;
    if (auto const* const source = context.drag->source();
        source != nullptr && screen.pointerCapture() == &source->view()) {
        screen.releasePointer();
    }
    context.endPress();
    return true;
}

bool escapeEndsDrag(Context& context, ::core::tui::InputEvent const& event) {
    auto const* const key = std::get_if<::core::tui::KeyEvent>(&event);
    if (key == nullptr || key->codepoint != 0 || key->key != ::core::tui::KeyCode::Escape) {
        return false;
    }
    return endDrag(context);
}

}  // namespace morph::tui::detail
