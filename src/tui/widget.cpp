// SPDX-License-Identifier: Apache-2.0

#include "tui/widget.hpp"

#include <algorithm>
#include <core/tui/Buffer.hpp>
#include <core/tui/Cell.hpp>
#include <core/tui/HoverState.hpp>
#include <core/tui/InputField.hpp>
#include <core/tui/KeyCode.hpp>
#include <core/tui/Modifier.hpp>
#include <core/tui/Screen.hpp>
#include <core/tui/Unicode.hpp>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <morph/ui/detail/chord.hpp>
#include <numeric>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <utility>
#include <variant>
#include <vector>

#include "tui/container_widgets.hpp"
#include "tui/display_widgets.hpp"
#include "tui/drag.hpp"
#include "tui/layout.hpp"
#include "tui/table_widget.hpp"

namespace morph::tui::detail {

using ::core::tui::EventResult;

namespace {

/// The plain view: painting and events go to the owner.
class View final : public Hosted<::core::tui::Component> {
public:
    using Hosted::Hosted;
    void render(::core::tui::Canvas& canvas) override {
        if (owner().container() == nullptr) {
            forgetDrawnBounds(*this);
        }
        owner().render(canvas);
    }
    /// Hands the event to the owner. A handler may destroy the owner meanwhile, and this view with it, so nothing is
    /// touched after the call.
    [[nodiscard]] EventResult onEvent(::core::tui::InputEvent const& event) override {
        return owner().dispatch(event);
    }
    void onFocus() override {
        if (hasOwner()) {
            owner().focusMoved(true);
        }
    }
    void onBlur() override {
        if (hasOwner()) {
            owner().focusMoved(false);
        }
    }

private:
    // None while the widget is being destroyed, which drops the focus.
    [[nodiscard]] bool hasOwner() const { return owner().context().ownerOf(this) != nullptr; }
};

}  // namespace

std::unique_ptr<::core::tui::Component> makeView(WidgetBase& owner) { return std::make_unique<View>(owner); }

WidgetBase::WidgetBase(Context& context) noexcept : _context{&context}, _sequence{++context.nextSequence} {}

void WidgetBase::applyTestId(std::string_view testId) {
    _testId = testId;
    _context->targetsChanged();
}

// The view is unregistered before the focus is cleared: clearing it calls the view's onBlur, which runs while the
// widget's own class is already destroyed and tells that apart by the view having no owner.
//
// core::tui's hover state keeps a raw pointer to the component last under the pointer, and its timer
// (`Screen::tickHover`) calls that component. The component may be this widget's view or one the widget owns (a
// dropdown's list), already gone by now, so any hover target is dropped. morph shows no tooltips, so losing a hover
// costs nothing.
WidgetBase::~WidgetBase() {
    auto& hover = _context->screen->hoverState();
    if (auto const current = hover.currentHover(); current.has_value() && current->target != nullptr) {
        hover.reset();
    }
    if (_view != nullptr) {
        _context->owners.erase(_view.get());
        if (_context->screen->focusedComponent() == _view.get()) {
            _context->screen->setFocus(nullptr);
        }
    }
    _context->forget(*this);
    if (_container != nullptr) {
        _container->forget(*this);
    }
}

WidgetBase& WidgetBase::of(ui::Widget& widget) {
    auto* const base = dynamic_cast<WidgetBase*>(&widget);
    if (base == nullptr) {
        throw std::logic_error{"morph::tui: a widget another backend created"};
    }
    return *base;
}

WidgetBase const& WidgetBase::of(ui::Widget const& widget) {
    auto const* const base = dynamic_cast<WidgetBase const*>(&widget);
    if (base == nullptr) {
        throw std::logic_error{"morph::tui: a widget another backend created"};
    }
    return *base;
}

// Last, as the focus following a dialog may run a handler (a field committing as it loses the focus) that destroys
// this widget.
void WidgetBase::applyVisible(bool visible) {
    if (!visible && !completeEdit()) {
        return;
    }
    _userVisible = visible;
    syncVisible();
    followDialogs(*_context);
}

void WidgetBase::setStructuralVisible(bool visible) {
    if (!visible && !completeEdit()) {
        return;
    }
    _structuralVisible = visible;
    syncVisible();
}

// A field out of reach reports nothing more, so what was typed is completed while it can still be reached.
bool WidgetBase::completeEdit() {
    auto* const focused = _context->screen != nullptr ? _context->screen->focusedComponent() : nullptr;
    if (_view == nullptr || focused == nullptr || focused == _context->givenUp || !isWithin(focused, *_view)) {
        return true;
    }
    auto* const field = dynamic_cast<::core::tui::InputField*>(focused);
    if (field == nullptr) {
        return true;
    }
    WidgetBase* alive = this;
    auto* const context = _context;
    context->watches.push_back(&alive);
    field->onBlur();
    std::erase(context->watches, &alive);
    return alive != nullptr;
}

void WidgetBase::syncVisible() {
    if (_view != nullptr) {
        _view->setVisible(shown());
    }
    refresh();
    closeUnreachablePopups(*_context);
    countSpinners(*_context);
    _context->targetsChanged();
}

void WidgetBase::applyEnabled(bool enabled) {
    if (!enabled && !completeEdit()) {
        return;
    }
    _enabled = enabled;
    refresh();
    closeUnreachablePopups(*_context);
}

bool WidgetBase::actionable() const {
    if (!shown() || !_enabled) {
        return false;
    }
    WidgetBase const* inner = this;
    for (ContainerBase const* outer = _container; outer != nullptr; inner = outer, outer = outer->container()) {
        if (!outer->shown() || !outer->enabled() || !outer->letsChildAct(*inner)) {
            return false;
        }
    }
    return true;
}

bool WidgetBase::displayed() const {
    if (!shown()) {
        return false;
    }
    WidgetBase const* inner = this;
    for (ContainerBase const* outer = _container; outer != nullptr; inner = outer, outer = outer->container()) {
        if (!outer->shown() || !outer->letsChildAct(*inner)) {
            return false;
        }
    }
    return true;
}

void WidgetBase::applyLayout(ui::LayoutHints const& hints) {
    _layout = hints;
    refresh();
}

void WidgetBase::applyDragKey(std::optional<ui::Key> const& key) {
    _dragKey = key;
    _context->drag->keyChanged(*this, key);
}

void WidgetBase::applyDropTarget(std::function<bool(ui::Key const&)> accepts,
                                 std::function<void(ui::Key, ui::DropPosition)> onDrop,
                                 ui::DropPositions const& positions) {
    _accepts = std::move(accepts);
    _onDrop = std::move(onDrop);
    _dropPositions = positions;
}

std::optional<ui::Axis> WidgetBase::listAxis() const {
    auto const* const parent = view().parent();
    auto const* const holder = parent != nullptr ? _context->ownerOf(parent) : nullptr;
    return holder != nullptr ? holder->arrangesAlong() : std::nullopt;
}

bool WidgetBase::accepts(ui::Key const& key) const {
    if (!isDropTarget()) {
        return false;
    }
    auto const predicate = _accepts;
    return !predicate || predicate(key);
}

void WidgetBase::drop(ui::Key key, ui::DropPosition position) const {
    auto const handler = _onDrop;
    if (handler) {
        handler(std::move(key), position);
    }
}

void WidgetBase::paint(::core::tui::Canvas& /*canvas*/) {}

namespace {

/// Where @p view was laid out this frame, in screen cells: its area placed in its parent's drawn bounds, as
/// core::tui places it before clipping.
::core::tui::Rect laidOutBounds(::core::tui::Component const& view) {
    auto const* const parent = view.parent();
    auto const origin = parent != nullptr ? parent->screenBounds() : ::core::tui::Rect{};
    return view.area().offset(origin.x, origin.y);
}

}  // namespace

std::string const& WidgetBase::effectiveSurface() const noexcept {
    WidgetBase const* widget = this;
    while (widget->_surface.empty() && widget->_container != nullptr) {
        widget = widget->_container;
    }
    return widget->_surface;
}

std::optional<ui::Tone> WidgetBase::effectiveRowTone() const noexcept {
    for (WidgetBase const* widget = this; widget != nullptr; widget = widget->_container) {
        if (widget->_rowTone) {
            return widget->_rowTone;
        }
    }
    return std::nullopt;
}

bool WidgetBase::effectiveRowMuted() const noexcept {
    for (WidgetBase const* widget = this; widget != nullptr; widget = widget->_container) {
        if (widget->_rowMuted) {
            return true;
        }
    }
    return false;
}

namespace {

/// Whether the terminal draws a surface inverted: the dark navigator column and the top bar of the app shell, joined
/// to the head's block or not.
[[nodiscard]] bool invertsSurface(std::string_view surface) noexcept {
    return surface == "sidebar" || surface == "toolbar" || surface == "toolbarJoined";
}

/// Marks every cell of @p area inverse: what an inverted surface does to what a widget on it painted. Set rather than
/// toggled, so a child painting over its container's cells does not invert them back.
void invert(::core::tui::Buffer& buffer, ::core::tui::Rect area) {
    for (int row = area.y; row < area.y + area.height; ++row) {
        for (int col = area.x; col < area.x + area.width; ++col) {
            if (auto* const cell = buffer.cellAt({.x = col, .y = row})) {
                cell->style.inverse = true;
            }
        }
    }
}

/// Flips every cell of @p area between reverse and normal video.
void flipInverse(::core::tui::Buffer& buffer, ::core::tui::Rect area) {
    for (int row = area.y; row < area.y + area.height; ++row) {
        for (int col = area.x; col < area.x + area.width; ++col) {
            if (auto* const cell = buffer.cellAt({.x = col, .y = row})) {
                cell->style.inverse = !cell->style.inverse;
            }
        }
    }
}

/// Draws every cell of @p area in @p foreground: what a toned table row does to what its cells painted. A selected
/// row's inverse, and every other attribute, stays.
void colour(::core::tui::Buffer& buffer, ::core::tui::Rect area, ::core::tui::Color foreground) {
    for (int row = area.y; row < area.y + area.height; ++row) {
        for (int col = area.x; col < area.x + area.width; ++col) {
            if (auto* const cell = buffer.cellAt({.x = col, .y = row})) {
                cell->style.fg = foreground;
            }
        }
    }
}

/// Marks every cell of @p area dim: what a muted table row does to what its cells painted.
void dim(::core::tui::Buffer& buffer, ::core::tui::Rect area) {
    for (int row = area.y; row < area.y + area.height; ++row) {
        for (int col = area.x; col < area.x + area.width; ++col) {
            if (auto* const cell = buffer.cellAt({.x = col, .y = row})) {
                cell->style.dim = true;
            }
        }
    }
}

}  // namespace

// A view whose drawn bounds are not a part of where it was laid out was not placed by a parent's area (an
// overlay): it is drawn as it is.
void WidgetBase::render(::core::tui::Canvas& canvas) {
    // The buffer keeps the cursor of the last frame. It is hidden before anything is drawn, so only the field that
    // has the focus shows it.
    auto const shownRoot = std::ranges::find_if(_context->roots, [](WidgetBase const* root) { return root->shown(); });
    if (shownRoot != _context->roots.end() && *shownRoot == this) {
        canvas.buffer().setCursorVisible(false);
    }
    auto const drawn = _view->screenBounds();
    auto const laidOut = laidOutBounds(*_view);
    if (drawn == laidOut || !laidOut.contains(drawn)) {
        _drawShift = {};
        paint(canvas);
    } else {
        _drawShift = {.x = drawn.x - laidOut.x, .y = drawn.y - laidOut.y};
        paintClipped(canvas, laidOut.size());
    }
    if (auto const tone = effectiveRowTone()) {
        colour(canvas.buffer(), drawn, toneStyle(canvas.theme(), *tone).fg);
    }
    if (effectiveRowMuted()) {
        dim(canvas.buffer(), drawn);
    }
    if (invertsSurface(effectiveSurface())) {
        invert(canvas.buffer(), drawn);
    }
    // The widget an open spotlight rings: the terminal dims nothing, so the target is marked instead. The mark flips
    // each cell's reverse video rather than setting it: a target already drawn inverse (a focused button, an entry
    // on an inverted surface) would show no change if it were set, and flipped it reads as the opposite of what the
    // widget normally looks like.
    if (_context->spotlit == this) {
        flipInverse(canvas.buffer(), drawn);
    }
}

// The scratch buffer spans the drawn rows, and the columns from the laid-out left edge to the drawn right one: a
// row starting above the buffer is dropped whole, while a string starting left of it would be.
void WidgetBase::paintClipped(::core::tui::Canvas& canvas, ::core::tui::Size laidOut) {
    auto& screen = canvas.buffer();
    auto const drawn = _view->screenBounds();
    int const left = _drawShift.x;
    ::core::tui::Buffer scratch{drawn.height, left + drawn.width};
    for (int row = 0; row < drawn.height; ++row) {
        for (int col = 0; col < drawn.width; ++col) {
            auto const* const from = screen.cellAt({.x = drawn.x + col, .y = drawn.y + row});
            auto* const into = scratch.cellAt({.x = left + col, .y = row});
            if (from != nullptr && into != nullptr) {
                *into = *from;
            }
        }
    }
    scratch.setCursor(-1, -1);
    scratch.setCursorVisible(true);

    ::core::tui::Canvas whole{
        scratch, {.x = 0, .y = -_drawShift.y, .width = laidOut.width, .height = laidOut.height}, canvas.theme()};
    paint(whole);

    for (int row = 0; row < drawn.height; ++row) {
        for (int col = 0; col < drawn.width; ++col) {
            auto const* const from = scratch.cellAt({.x = left + col, .y = row});
            auto* const into = screen.cellAt({.x = drawn.x + col, .y = drawn.y + row});
            if (from == nullptr || into == nullptr) {
                continue;
            }
            *into = *from;
            // The wide character this cell continues lies left of the drawn part.
            if (col == 0 && from->isContinuation()) {
                into->reset(from->style);
            }
        }
    }

    auto const cursor = scratch.cursor();
    if (cursor.x >= 0) {
        ::core::tui::Point const cell{.x = cursor.x - left, .y = cursor.y};
        bool const shown = cell.x >= 0 && cell.y >= 0 && cell.x < drawn.width && cell.y < drawn.height;
        if (shown) {
            screen.setCursor(drawn.y + cell.y, drawn.x + cell.x);
        }
        screen.setCursorVisible(shown && scratch.cursorVisible());
    } else if (!scratch.cursorVisible()) {
        screen.setCursorVisible(false);
    }
}

void WidgetBase::place(::core::tui::Rect area) {
    if (area.empty()) {
        _view->setArea({});
        return;
    }
    auto const shift = _container != nullptr ? _container->drawShift() : ::core::tui::Point{};
    _view->setArea(area.offset(-shift.x, -shift.y));
}

EventResult WidgetBase::key(::core::tui::KeyEvent const& /*key*/) { return EventResult::Ignored; }

void WidgetBase::click(::core::tui::Point /*cell*/) { activate(); }

void WidgetBase::pressAt(::core::tui::Point /*cell*/) {}

void WidgetBase::dragTo(::core::tui::Point /*cell*/) {}

bool WidgetBase::wheel(int /*delta*/) { return false; }

EventResult WidgetBase::paste(std::string_view /*text*/) { return EventResult::Ignored; }

// NOLINTNEXTLINE(readability-function-cognitive-complexity): the order a key is offered in: own chord, control, ancestors
EventResult WidgetBase::dispatch(::core::tui::InputEvent const& event) {
    if (escapeEndsDrag(*_context, event)) {
        return EventResult::Handled;
    }
    if (auto const* mouse = std::get_if<::core::tui::MouseEvent>(&event)) {
        return pointer(*mouse);
    }
    if (auto const* pasted = std::get_if<::core::tui::PasteEvent>(&event);
        pasted != nullptr && actionable() && !blockedByDialog()) {
        return paste(pasted->text);
    }
    if (auto const* pressed = std::get_if<::core::tui::KeyEvent>(&event);
        pressed != nullptr && actionable() && !blockedByDialog()) {
        // A chord the widget declares comes before its own handling of the key: declaring it on this very node is
        // how an author says the key means something else here. Either handler may destroy the widget, so a handled
        // key returns at once.
        bool const keysFirst = ownKeysFirst();
        if (keysFirst) {
            if (EventResult const result = key(*pressed); result != EventResult::Ignored) {
                return result;
            }
            // A chord of one bare key, or one with Shift, is about the widget's content and not what has the focus.
            auto const held = ::core::tui::withoutLockKeys(pressed->modifiers);
            if (held == ::core::tui::Modifier::None || held == ::core::tui::Modifier::Shift) {
                return EventResult::Ignored;
            }
        }
        if (EventResult const result = chord(*pressed); result != EventResult::Ignored) {
            return result;
        }
        if (keysFirst) {
            return EventResult::Ignored;
        }
        // Inside a spotlight the card's chords come before this widget's own keys; Enter and Space stay its own.
        if (!isActivation(*pressed)) {
            if (EventResult const result = spotlightChord(*pressed); result != EventResult::Ignored) {
                return result;
            }
        }
        EventResult const own = key(*pressed);
        if (own != EventResult::Ignored || isActivation(*pressed)) {
            return own;
        }
        // The focus is on an open spotlight's target: the card's chords run only for a key the target did not take.
        return targetChord(*pressed);
    }
    return EventResult::Ignored;
}

void WidgetBase::applyKeys(std::vector<std::string> const& chords, std::function<void(std::string)> onChord) {
    _chords = chords;
    _onChord = std::move(onChord);
}

// A chord this widget declares stops here, so a container further out that declares it too never sees it: the
// screen bubbles a key from the focused view outwards, and the innermost declarer is the first to answer. The
// handler is called through a copy, since it may destroy this widget.
EventResult WidgetBase::chord(::core::tui::KeyEvent const& key) {
    auto const declared =
        std::ranges::find_if(_chords, [&key](std::string const& chord) { return matchesChord(chord, key); });
    if (declared == _chords.end()) {
        return EventResult::Ignored;
    }
    if (_onChord) {
        auto const handler = _onChord;
        // NOLINTNEXTLINE(performance-unnecessary-copy-initialization): the handler may drop it
        std::string const pressed = *declared;
        // What is typed in the field the key came from is reported first, so a chord that saves saves it. Escape is
        // how an edit is given up, so it reports nothing, nor does what its handler hides or takes the focus from.
        if (ui::detail::isEscapeChord(pressed)) {
            _context->giveUpEdit();
            handler(pressed);
            return EventResult::Handled;
        }
        if (!_view->focused() && !completeEdit()) {
            return EventResult::Handled;
        }
        handler(pressed);
    }
    return EventResult::Handled;
}

EventResult WidgetBase::outerChord(::core::tui::KeyEvent const& key) {
    for (auto const* outer = view().parent(); outer != nullptr; outer = outer->parent()) {
        auto* const widget = _context->ownerOf(outer);
        if (widget == nullptr || !widget->actionable()) {
            continue;
        }
        if (EventResult const result = widget->chord(key); result != EventResult::Ignored) {
            return result;
        }
    }
    return EventResult::Ignored;
}

// The focus is on an open spotlight's target, outside its box, and the target did not take the key: the card's chords
// run, so the spotlight and every container inside it are tried, outermost first.
EventResult WidgetBase::targetChord(::core::tui::KeyEvent const& key) {
    for (WidgetBase* const candidate : std::vector<WidgetBase*>{_context->spotlights}) {
        auto* const spotlight = dynamic_cast<ContainerBase*>(candidate);
        WidgetBase const* const target = spotlight == nullptr ? nullptr : spotlight->passesThrough();
        if (target == nullptr || !spotlight->isOpenSpotlight() || !isWithin(_view.get(), target->view())) {
            continue;
        }
        // NOLINTNEXTLINE(misc-no-recursion): the widget tree is walked down.
        auto const walk = [&key](auto const& self, WidgetBase& node) -> EventResult {
            if (EventResult const result = node.chord(key); result != EventResult::Ignored) {
                return result;
            }
            if (auto const* const container = dynamic_cast<ContainerBase*>(&node)) {
                for (WidgetBase* const child :
                     std::vector<WidgetBase*>{container->children().begin(), container->children().end()}) {
                    if (EventResult const result = self(self, *child); result != EventResult::Ignored) {
                        return result;
                    }
                }
            }
            return EventResult::Ignored;
        };
        return walk(walk, *spotlight);
    }
    return EventResult::Ignored;
}

EventResult WidgetBase::spotlightChord(::core::tui::KeyEvent const& key) {
    ContainerBase const* spotlight = nullptr;
    for (ContainerBase const* outer = _container; outer != nullptr; outer = outer->container()) {
        if (outer->isOpenSpotlight()) {
            spotlight = outer;
            break;
        }
    }
    if (spotlight == nullptr) {
        return EventResult::Ignored;
    }
    for (ContainerBase* outer = _container; outer != nullptr; outer = outer->container()) {
        bool const last = outer == spotlight;
        if (EventResult const result = outer->chord(key); result != EventResult::Ignored) {
            return result;
        }
        if (last) {
            break;
        }
    }
    return EventResult::Ignored;
}

// A widget that takes no focus itself gives it to the first one inside it that does.
void WidgetBase::takeFocus() {
    WidgetBase* target = this;
    if (!wantsFocus()) {
        std::vector<::core::tui::Component*> inside;
        collectFocusable(*this, inside);
        if (!inside.empty()) {
            target = _context->ownerOf(inside.front());
        }
    }
    static_cast<void>(focusWidget(*_context, target));
}

void paintFieldMarks(::core::tui::Canvas& canvas, std::string_view marks) {
    if (marks.empty() || canvas.height() < 1) {
        return;
    }
    int const width = static_cast<int>(marks.size());
    if (width > canvas.width()) {
        return;
    }
    canvas.putString(0, canvas.width() - width, marks, canvas.theme().warning);
}

void paintFieldDescription(::core::tui::Canvas& canvas, std::string_view description, ui::Tone tone) {
    ::core::tui::Style const& style =
        tone == ui::Tone::Neutral ? canvas.theme().textMuted : toneStyle(canvas.theme(), tone);
    int row = 0;
    for (auto const line : splitLines(description)) {
        if (row >= canvas.height()) {
            return;
        }
        canvas.putString(row, 0, line, style);
        ++row;
    }
}

::core::tui::Canvas paintFieldCaption(::core::tui::Canvas& canvas, std::string_view caption, bool required,
                                      std::string_view hint) {
    if (caption.empty()) {
        return canvas.subcanvas({.x = 0, .y = 0, .width = canvas.width(), .height = canvas.height()});
    }
    if (canvas.height() > 0) {
        int end = canvas.putString(0, 0, caption, canvas.theme().textNormal);
        if (required) {
            end += canvas.putString(0, end, kRequiredMark, canvas.theme().error);
        }
        if (!hint.empty()) {
            canvas.putString(0, end, std::string{kHintSeparator} + std::string{hint}, canvas.theme().textNormal);
        }
    }
    return canvas.subcanvas({.x = 0, .y = 1, .width = canvas.width(), .height = std::max(0, canvas.height() - 1)});
}

::core::tui::Size withFieldCaption(::core::tui::Size control, std::string_view caption, bool required,
                                   std::string_view hint) {
    if (caption.empty()) {
        return control;
    }
    int const mark = required ? displayWidth(kRequiredMark) : 0;
    int const hinted = hint.empty() ? 0 : displayWidth(kHintSeparator) + displayWidth(hint);
    return {.width = std::max(control.width, displayWidth(caption) + mark + hinted), .height = control.height + 1};
}

EventResult WidgetBase::pointer(::core::tui::MouseEvent const& mouse) {
    using Type = ::core::tui::MouseEvent::Type;
    if (blockedByDialog()) {
        if (mouse.type == Type::Press || _context->pressed == this) {
            _context->endPress();
        }
        return EventResult::Handled;
    }
    if (mouse.type == Type::ScrollUp || mouse.type == Type::ScrollDown) {
        bool const handled = actionable() && wheel(mouse.type == Type::ScrollUp ? -1 : 1);
        return handled ? EventResult::Handled : EventResult::Ignored;
    }
    if (mouse.type == Type::Press) {
        _context->userActs();
        return press(mouse);
    }
    if (mouse.type == Type::Release) {
        return release(mouse);
    }
    return move(mouse);
}

::core::tui::Point WidgetBase::cellOf(::core::tui::MouseEvent const& mouse) const noexcept {
    return {.x = mouse.x - 1 + _drawShift.x, .y = mouse.y - 1 + _drawShift.y};
}

// core::tui made the event relative to the view's screen bounds, so adding them back gives the cell the terminal
// reported, even for a view that has moved or was not drawn since.
::core::tui::Point WidgetBase::viewportCellOf(::core::tui::MouseEvent const& mouse) const noexcept {
    auto const bounds = _view->screenBounds();
    return {.x = bounds.x + mouse.x - 1, .y = bounds.y + mouse.y - 1};
}

// The innermost widget that has a menu takes the press. This widget is the one under the pointer, and it asks those
// around it itself: core::tui bubbles the event with the coordinates of the view it hit, which say nothing to an
// ancestor of where the pointer is in it.
void WidgetBase::contextPressAt(::core::tui::Point point) {
    for (auto const* outer = &view(); outer != nullptr; outer = outer->parent()) {
        auto* const widget = _context->ownerOf(outer);
        if (widget == nullptr || !widget->actionable()) {
            continue;
        }
        auto const drawn = widget->view().screenBounds();
        auto const cut = widget->drawShift();
        if (widget->contextPress({.x = point.x - drawn.x + cut.x, .y = point.y - drawn.y + cut.y})) {
            return;
        }
    }
}

// Any press ends an earlier gesture whose release never arrived, whether or not this widget takes the new one, and
// the drag it started. A right press goes to `contextPress`. Handling a left press makes this view the screen's
// pointer capture target, so the moves and the release that follow come here wherever the pointer goes. A widget with
// a drag key arms a drag, and still takes the press as any other (a slider's thumb jumps to it).
//
// core::tui bubbles a press its first view ignored with that view's coordinates, so the first widget notes where on
// the screen the press was, and one around it reads its own cell from there.
EventResult WidgetBase::press(::core::tui::MouseEvent const& mouse) {
    WidgetBase const* const first = std::exchange(_context->ignoredPress.widget, nullptr);
    bool const bubbled = first != nullptr && first != this && isWithin(&first->view(), view());
    auto const point = bubbled ? _context->ignoredPress.point : viewportCellOf(mouse);
    _context->endPress();
    // The right button opens a context menu where the widget has one; it starts no gesture, so its release clicks
    // nothing.
    if (mouse.button == 2) {
        contextPressAt(point);
        return EventResult::Handled;
    }
    if (mouse.button != 0 || !actionable() || !(takesPress() || _dragKey)) {
        if (_container != nullptr) {
            _context->ignoredPress = {.widget = bubbled ? first : this, .point = point};
        }
        return EventResult::Ignored;
    }
    _context->pressed = this;
    auto* const context = _context;
    auto const bounds = _view->screenBounds();
    ::core::tui::Point const cell{.x = point.x - bounds.x + _drawShift.x, .y = point.y - bounds.y + _drawShift.y};
    if (focusesOnPress()) {
        // Moving the focus may run a handler that destroys this widget; then `pressed` is cleared, nothing more of
        // the press happens and the release clicks nothing.
        static_cast<void>(focusWidget(*context, this));
    }
    if (context->pressed == this && actionable()) {
        if (_dragKey) {
            context->drag->press(*this, *_dragKey, point);
        }
        _pressActs = actsAt(cell);
        if (_pressActs) {
            pressAt(cell);
        }
    }
    return EventResult::Handled;
}

// A move belongs to the press this widget took, wherever the pointer is: the press made this view the capture. One
// that reaches it by hit-testing instead finds the capture ended without a release (a press that reached no widget
// ends it), so that press is over. A drag source's moves drag it, not its own content.
EventResult WidgetBase::move(::core::tui::MouseEvent const& mouse) {
    if (_context->pressed != this) {
        return EventResult::Ignored;
    }
    if (_context->screen->pointerCapture() != _view.get()) {
        _context->endPress();
        return EventResult::Ignored;
    }
    if (auto& drag = *_context->drag; drag.source() == this) {
        drag.move(viewportCellOf(mouse));
    } else if (actionable() && _pressActs) {
        dragTo(cellOf(mouse));
    }
    return EventResult::Handled;
}

// A release that ends a drag is no click, and its drop handler, run last, may have destroyed this widget. Otherwise a
// release clicks only inside the view and only while the widget is still actionable: its container may have been
// disabled or hidden since the press.
EventResult WidgetBase::release(::core::tui::MouseEvent const& mouse) {
    if (_context->pressed != this) {
        return EventResult::Ignored;
    }
    _context->pressed = nullptr;
    if (pressEnded()) {
        return EventResult::Handled;
    }
    if (auto& drag = *_context->drag; drag.source() == this && drag.release(viewportCellOf(mouse))) {
        return EventResult::Handled;
    }
    ::core::tui::Point const cell{.x = mouse.x - 1, .y = mouse.y - 1};
    auto const bounds = _view->screenBounds();
    bool const inside = cell.x >= 0 && cell.y >= 0 && cell.x < bounds.width && cell.y < bounds.height;
    // A widget that took the press only to arm a drag has no click of its own: the press that did not become a drag
    // is the click of the nearest container that takes one, as it would have been had this widget no drag key.
    if (inside && actionable() && !takesPress()) {
        for (auto* holder = container(); holder != nullptr; holder = holder->container()) {
            if (holder->takesPress() && holder->actionable()) {
                auto const held = holder->view().screenBounds();
                auto const cut = holder->drawShift();
                ::core::tui::Point const point{.x = bounds.x + cell.x - held.x + cut.x,
                                               .y = bounds.y + cell.y - held.y + cut.y};
                if (holder->actsAt(point)) {
                    holder->clickWith(point, mouse.modifiers);
                }
                return EventResult::Handled;
            }
        }
    }
    ::core::tui::Point const point{.x = cell.x + _drawShift.x, .y = cell.y + _drawShift.y};
    if (inside && actionable() && actsAt(point)) {
        clickWith(point, mouse.modifiers);
    }
    return EventResult::Handled;
}

void WidgetBase::refresh() const {
    _context->sizesChanged();
    _context->screen->invalidate();
}

// The epoch is read before measuring: a change made meanwhile leaves the result unkept rather than kept stale.
::core::tui::Size WidgetBase::naturalSize() const {
    if (auto const epoch = _context->sizeEpoch; _natural.epoch != epoch) {
        _natural = {.epoch = epoch, .value = measureNatural()};
    }
    return _natural.value;
}

int WidgetBase::contentMinimumWidth() const {
    if (auto const epoch = _context->sizeEpoch; _contentMinimum.epoch != epoch) {
        _contentMinimum = {.epoch = epoch, .value = measureContentMinimum()};
    }
    return _contentMinimum.value;
}

// A table's rows leave a lifted cell out of their height.
void WidgetBase::setLifted(bool lifted) noexcept {
    if (lifted != _lifted) {
        _lifted = lifted;
        _context->sizesChanged();
    }
}

// A control with no label of its own draws its name.
void WidgetBase::applyAccessibleName(std::string_view name) {
    if (name != _accessibleName) {
        _accessibleName = name;
        refresh();
    }
}

bool WidgetBase::blockedByDialog() const {
    auto* const dialog = activeDialog(*_context);
    if (dialog == nullptr || isWithin(_view.get(), dialog->host())) {
        return false;
    }
    WidgetBase const* const through = dialog->passesThrough();
    return through == nullptr || !isWithin(_view.get(), through->view());
}

ContainerBase::~ContainerBase() {
    for (auto* child : _children) {
        child->setContainer(nullptr);
    }
}

ContainerBase& ContainerBase::of(ui::ContainerWidget& container) {
    auto* const base = dynamic_cast<ContainerBase*>(&container);
    if (base == nullptr) {
        throw std::logic_error{"morph::tui: a container another backend created"};
    }
    return *base;
}

ContainerBase const& ContainerBase::of(ui::ContainerWidget const& container) {
    auto const* const base = dynamic_cast<ContainerBase const*>(&container);
    if (base == nullptr) {
        throw std::logic_error{"morph::tui: a container another backend created"};
    }
    return *base;
}

void ContainerBase::attach(WidgetBase& child) {
    _children.push_back(&child);
    child.setContainer(this);
    hostOf(child).addChild(child.view(), ::core::tui::LayoutParams{.area = {}, .visible = child.shown()});
    childAttached(child);
    refresh();
}

void ContainerBase::forget(WidgetBase& child) {
    std::erase(_children, &child);
    childForgotten(child);
    if (container() != nullptr) {
        container()->grandchildForgotten(*this, child);
    }
    refresh();
}

void ContainerBase::move(WidgetBase& child, std::size_t index) {
    auto const found = std::ranges::find(_children, &child);
    if (found == _children.end()) {
        return;
    }
    _children.erase(found);
    auto const position = static_cast<std::ptrdiff_t>(std::min(index, _children.size()));
    _children.insert(std::next(_children.begin(), position), &child);
    refresh();
}

void ContainerBase::take(WidgetBase& child, std::size_t index) {
    auto& screen = *child.context().screen;
    auto* focused = screen.focusedComponent();
    if (focused != nullptr && !isWithin(focused, child.view())) {
        focused = nullptr;
    }
    // Out of reach here the focus cannot stay, and a field out of reach reports nothing more.
    if (focused != nullptr && !actionable()) {
        focused = nullptr;
        if (!child.completeEdit()) {
            return;
        }
    }
    // A view that changes its parent leaves the screen for a moment, which takes the focus from it.
    std::optional<GivenUpEdit> kept;
    if (focused != nullptr) {
        kept.emplace(child.context());
    }
    if (auto* const from = child.container()) {
        from->forget(child);
    }
    attach(child);
    move(child, index);
    if (focused != nullptr) {
        screen.setFocus(focused);
    }
}

std::vector<WidgetBase*> ContainerBase::shownChildren() const {
    std::vector<WidgetBase*> shown;
    std::ranges::copy_if(_children, std::back_inserter(shown), [](WidgetBase const* child) { return child->shown(); });
    return shown;
}

std::vector<::core::tui::Rect> ContainerBase::childAreas(::core::tui::Size /*size*/) const { return {}; }

void ContainerBase::placeChildren(std::span<::core::tui::Rect const> areas) const {
    auto area = areas.begin();
    for (auto* child : _children) {
        // A lifted cell is placed by the table that lifted it.
        if (!child->lifted()) {
            child->place(area != areas.end() ? *area : ::core::tui::Rect{});
        }
        if (area != areas.end()) {
            ++area;
        }
    }
}

void ContainerBase::childAttached(WidgetBase& /*child*/) {}

void ContainerBase::childForgotten(WidgetBase& /*child*/) {}

void ContainerBase::grandchildForgotten(WidgetBase& /*child*/, WidgetBase& /*grandchild*/) {}

::core::tui::Size requestedSize(WidgetBase const& widget) {
    auto size = widget.naturalSize();
    auto const& hints = widget.layout();
    if (hints.width.kind == ui::Sizing::Kind::Fixed) {
        size.width = std::max(0, hints.width.amount);
    }
    if (hints.height.kind == ui::Sizing::Kind::Fixed) {
        size.height = std::max(0, hints.height.amount);
    }
    auto const clamp = [](int extent, layout::Bounds bounds) {
        return std::clamp(extent, bounds.minimum, std::max(bounds.minimum, bounds.maximum));
    };
    size.width = clamp(size.width, layout::boundsOf(hints.minWidth, hints.maxWidth));
    size.height = clamp(size.height, layout::boundsOf(hints.minHeight, hints.maxHeight));
    return size;
}

::core::tui::Size summedNaturalSize(std::span<WidgetBase* const> children, ui::Axis axis, int gap) {
    bool const vertical = axis == ui::Axis::Vertical;
    int along = 0;
    int across = 0;
    int count = 0;
    for (auto const* child : children) {
        if (!child->shown()) {
            continue;
        }
        auto natural = requestedSize(*child);
        natural.width = std::max(natural.width, child->contentMinimumWidth());
        along += vertical ? natural.height : natural.width;
        across = std::max(across, vertical ? natural.width : natural.height);
        ++count;
    }
    if (count > 1) {
        along += gap * (count - 1);
    }
    return vertical ? ::core::tui::Size{.width = across, .height = along}
                    : ::core::tui::Size{.width = along, .height = across};
}

ui::Sizing stretchSizingOf(WidgetBase const& child, bool vertical) {
    ui::Sizing sizing = vertical ? child.layout().height : child.layout().width;
    if (sizing.kind == ui::Sizing::Kind::Content && child.expandsByDefault()) {
        sizing = ui::Sizing::stretch(1);
    }
    return sizing;
}

::core::tui::Size stackNaturalSize(std::span<WidgetBase* const> children, ui::Axis axis, int gap) {
    bool const vertical = axis == ui::Axis::Vertical;
    std::int64_t others = 0;
    std::int64_t weights = 0;
    std::vector<std::pair<std::int64_t, std::int64_t>> stretching;  // each one's natural and weight
    int across = 0;
    int count = 0;
    for (auto const* child : children) {
        if (!child->shown()) {
            continue;
        }
        auto natural = requestedSize(*child);
        natural.width = std::max(natural.width, child->contentMinimumWidth());
        int along = vertical ? natural.height : natural.width;
        across = std::max(across, vertical ? natural.width : natural.height);
        ++count;
        ui::Sizing const sizing = stretchSizingOf(*child, vertical);
        if (sizing.kind != ui::Sizing::Kind::Stretch) {
            others += along;
            continue;
        }
        // A spacer asks for nothing: it is empty, and takes only what the others leave.
        if ((vertical ? child->layout().height : child->layout().width).kind == ui::Sizing::Kind::Content &&
            child->expandsByDefault()) {
            along = 0;
        }
        std::int64_t const weight = std::max(1, sizing.amount);
        weights += weight;
        stretching.emplace_back(along, weight);
    }
    // Each child needs a share of at least its natural, and the shares are proportional to the weights, so the
    // stretching children together need the largest of `n * W / w`, rounded up to a whole cell.
    std::int64_t shared = 0;
    for (auto const& [natural, weight] : stretching) {
        shared = std::max(shared, ((natural * weights) + weight - 1) / weight);
    }
    std::int64_t total = others + shared + (count > 1 ? std::int64_t{gap} * (count - 1) : 0);
    total = std::min<std::int64_t>(total, std::numeric_limits<int>::max());
    int const length = static_cast<int>(total);
    return vertical ? ::core::tui::Size{.width = across, .height = length}
                    : ::core::tui::Size{.width = length, .height = across};
}

namespace {

/// What every child of one `arrangeStack` call shares.
struct Placement {
    ::core::tui::Rect area{};  ///< The stack's area, parent-relative.
    bool vertical = true;      ///< Whether the main axis is vertical.
};

/// @p size along the main axis.
int mainExtent(::core::tui::Size size, bool vertical) { return vertical ? size.height : size.width; }

/// The slot at @p offset, @p extent long, along the main axis; across, @p child's sizing, bounds and alignment
/// (its own, else the stack's @p align) decide its extent and where it sits.
::core::tui::Rect slotOf(WidgetBase const& child, Placement const& placement, int offset, int extent,
                         ui::Align align) {
    auto const& area = placement.area;
    ui::LayoutHints const& hints = child.layout();
    ui::Align const placed = hints.alignSelf.value_or(align);
    ::core::tui::Size const requested = requestedSize(child);
    if (placement.vertical) {
        // Across a column the content minimum raises the child's width as it does along a row.
        layout::Bounds bounds = layout::boundsOf(hints.minWidth, hints.maxWidth);
        bounds.minimum = std::max(bounds.minimum, child.contentMinimumWidth());
        int const width =
            alignedExtent(placed, hints.width, std::max(requested.width, bounds.minimum), area.width, bounds);
        return {.x = area.x + alignedOffset(placed, width, area.width),
                .y = area.y + offset,
                .width = width,
                .height = extent};
    }
    int const height = alignedExtent(placed, hints.height, requested.height, area.height,
                                     layout::boundsOf(hints.minHeight, hints.maxHeight));
    return {.x = area.x + offset,
            .y = area.y + alignedOffset(placed, height, area.height),
            .width = extent,
            .height = height};
}

/// The solver's mode: the shown children share the area; the hidden ones get none of it.
void solvedAreas(std::span<WidgetBase* const> children, Placement const& placement, StackSpec const& spec,
                 std::span<::core::tui::Rect> areas) {
    std::vector<WidgetBase const*> placed;
    placed.reserve(children.size());
    std::vector<::core::tui::Rect*> slots;
    slots.reserve(children.size());
    std::vector<layout::Item> items;
    items.reserve(children.size());
    for (auto const [child, area] : std::views::zip(children, areas)) {
        if (!child->shown()) {
            continue;
        }
        ui::Sizing const sizing = stretchSizingOf(*child, placement.vertical);
        placed.push_back(child);
        slots.push_back(&area);
        ui::LayoutHints const& hints = child->layout();
        layout::Bounds bounds = placement.vertical ? layout::boundsOf(hints.minHeight, hints.maxHeight)
                                                   : layout::boundsOf(hints.minWidth, hints.maxWidth);
        if (!placement.vertical) {
            // A badge, or a stack holding one, is raised to the room its content needs.
            bounds.minimum = std::max(bounds.minimum, child->contentMinimumWidth());
        }
        items.push_back(layout::Item{.sizing = sizing,
                                     .natural = mainExtent(child->naturalSize(), placement.vertical),
                                     .minimum = bounds.minimum,
                                     .maximum = bounds.maximum});
    }
    auto const length = placement.vertical ? placement.area.height : placement.area.width;
    auto const extents = layout::distribute(items, layout::Track{.length = length, .gap = spec.gap});

    // The spare length, placed by `justify` while no shown child stretches: before the first child for `center`
    // and `end`, or in the gaps for `between`, the remainder one cell at a time from the first gap.
    int lead = 0;
    int extraGap = 0;
    int remainder = 0;
    bool const stretches = std::ranges::any_of(
        items, [](layout::Item const& item) { return item.sizing.kind == ui::Sizing::Kind::Stretch; });
    int const used = std::accumulate(extents.begin(), extents.end(), 0) +
                     (spec.gap * std::max(0, static_cast<int>(extents.size()) - 1));
    if (int const spare = length - used; !stretches && spare > 0) {
        if (spec.justify == ui::Justify::Center) {
            lead = spare / 2;
        } else if (spec.justify == ui::Justify::End) {
            lead = spare;
        } else if (spec.justify == ui::Justify::Between && extents.size() > 1) {
            int const gaps = static_cast<int>(extents.size()) - 1;
            extraGap = spare / gaps;
            remainder = spare % gaps;
        }
    }
    int offset = lead;
    for (auto const [child, slot, extent] : std::views::zip(placed, slots, extents)) {
        *slot = slotOf(*child, placement, offset, extent, spec.align);
        offset += extent + spec.gap + extraGap + (remainder > 0 ? 1 : 0);
        remainder = std::max(0, remainder - 1);
    }
}

/// The extents' mode: each child takes the next extent, a hidden one keeping its slot empty.
void columnAreas(std::span<WidgetBase* const> children, Placement const& placement, StackSpec const& spec,
                 std::span<::core::tui::Rect> areas) {
    auto given = spec.extents.begin();
    auto place = spec.places.begin();
    int offset = 0;
    for (auto const [child, area] : std::views::zip(children, areas)) {
        int extent = 0;
        if (given != spec.extents.end()) {
            extent = std::max(*given, 0);
            ++given;
        } else {
            extent = mainExtent(child->naturalSize(), placement.vertical);
        }
        CellPlace const placed =
            place != spec.places.end() ? *place++ : CellPlace{.across = ui::Align::Start, .down = spec.align};
        if (child->shown()) {
            area = slotOf(*child, placement, offset, extent, placed.down);
            // A cell placed at its natural width sits where its column asks; a wider one fills the column.
            if (!placement.vertical && child->placedAcrossColumn() &&
                (placed.across == ui::Align::Center || placed.across == ui::Align::End)) {
                int const space = extent;
                int const natural = std::min(requestedSize(*child).width, space);
                area.x += alignedOffset(placed.across, natural, space);
                area.width = natural;
            }
        }
        offset += extent + spec.gap;
    }
}

}  // namespace

int alignedOffset(ui::Align align, int extent, int space) noexcept {
    int const spare = std::max(0, space - extent);
    switch (align) {
        case ui::Align::Center:
            return spare / 2;
        case ui::Align::End:
            return spare;
        case ui::Align::Start:
        case ui::Align::Stretch:
        default:
            return 0;
    }
}

int alignedExtent(ui::Align align, ui::Sizing sizing, int requested, int space, layout::Bounds bounds) noexcept {
    if (align != ui::Align::Stretch && sizing.kind == ui::Sizing::Kind::Content) {
        return std::clamp(requested, 0, std::max(0, space));
    }
    return layout::crossExtent(sizing, space, bounds);
}

void bleedAreas(std::span<WidgetBase* const> children, std::vector<::core::tui::Rect>& areas, ::core::tui::Rect span) {
    for (auto const [child, area] : std::views::zip(children, areas)) {
        if (child->shown() && (child->layout().bleed || child->passesBleed()) && area.width > 0 && area.height > 0) {
            area.x = span.x;
            area.width = span.width;
        }
    }
}

std::vector<::core::tui::Rect> stackAreas(std::span<WidgetBase* const> children, ::core::tui::Rect area,
                                          StackSpec const& spec) {
    Placement const placement{.area = area, .vertical = spec.axis == ui::Axis::Vertical};
    std::vector<::core::tui::Rect> areas(children.size());
    if (spec.extents.empty()) {
        solvedAreas(children, placement, spec, areas);
    } else {
        columnAreas(children, placement, spec, areas);
    }
    return areas;
}

void arrangeStack(std::span<WidgetBase* const> children, ::core::tui::Rect area, StackSpec const& spec) {
    for (auto const [child, placed] : std::views::zip(children, stackAreas(children, area, spec))) {
        child->place(placed);
    }
}

std::vector<std::string_view> splitLines(std::string_view text) {
    std::vector<std::string_view> lines;
    std::size_t start = 0;
    for (;;) {
        auto const end = text.find('\n', start);
        lines.push_back(text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start));
        if (end == std::string_view::npos) {
            return lines;
        }
        start = end + 1;
    }
}

std::string printable(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t at = 0; at < text.size(); ++at) {
        char const letter = text.at(at);
        if (letter == '\r' && at + 1 < text.size() && text.at(at + 1) == '\n') {
            continue;
        }
        bool const control = static_cast<unsigned char>(letter) < 0x20 && letter != '\n';
        out += control ? ' ' : letter;
    }
    return out;
}

std::string oneRow(std::string_view text) {
    std::string out = printable(text);
    std::ranges::replace(out, '\n', ' ');
    return out;
}

int displayWidth(std::string_view text) { return ::core::tui::stringWidth(text); }

std::string elidedLine(std::string_view line, int width) {
    if (displayWidth(line) <= width) {
        return std::string{line};
    }
    if (width <= 0) {
        return {};
    }
    std::size_t kept = 0;
    while (kept < line.size()) {
        std::size_t next = kept + 1;
        while (next < line.size() && (static_cast<unsigned char>(line.at(next)) & 0xC0U) == 0x80U) {
            ++next;
        }
        if (displayWidth(line.substr(0, next)) > width - 1) {
            break;
        }
        kept = next;
    }
    return std::string{line.substr(0, kept)} + "…";
}

ui::Align alignOfText(ui::TextAlign align) noexcept {
    switch (align) {
        case ui::TextAlign::Center:
            return ui::Align::Center;
        case ui::TextAlign::End:
            return ui::Align::End;
        case ui::TextAlign::Start:
        default:
            return ui::Align::Start;
    }
}

namespace {

// The width in cells of each line @p runs break into: a line break starts the next line while @p multiline, and is a
// space otherwise.
std::vector<int> runLineWidths(std::vector<ui::TextSpan> const& runs, bool multiline) {
    std::vector<int> widths{0};
    for (ui::TextSpan const& run : runs) {
        bool first = true;
        for (auto const line : splitLines(run.text)) {
            if (!first) {
                if (multiline) {
                    widths.push_back(0);
                } else {
                    ++widths.back();
                }
            }
            first = false;
            widths.back() += displayWidth(line);
        }
    }
    return widths;
}

}  // namespace

void paintRuns(::core::tui::Canvas& canvas, std::vector<ui::TextSpan> const& runs, ::core::tui::Style const& style,
               bool multiline, int row, int column, ui::TextAlign align) {
    std::vector<int> widths;
    int const firstRow = row;
    ui::Align const place = alignOfText(align);
    auto const offsetOf = [&](int line) {
        return alignedOffset(place, widths.at(static_cast<std::size_t>(line)), canvas.width());
    };
    if (align != ui::TextAlign::Start) {
        widths = runLineWidths(runs, multiline);
        column = offsetOf(0);
    }
    for (ui::TextSpan const& run : runs) {
        ::core::tui::Style runStyle = style;
        runStyle.bold = style.bold || run.strong;
        if (run.action) {
            // The banner's link: the accent, underlined.
            runStyle.fg = canvas.theme().textAccent.fg;
            runStyle.underline = true;
        }
        if (run.tone != ui::Tone::Neutral) {
            runStyle.fg = toneStyle(canvas.theme(), run.tone).fg;
        }
        bool first = true;
        for (auto const line : splitLines(run.text)) {
            if (!first) {
                if (multiline) {
                    ++row;
                    column = widths.empty() ? 0 : offsetOf(row - firstRow);
                } else {
                    column += canvas.putString(row, column, " ", runStyle);
                }
            }
            first = false;
            if (row >= canvas.height()) {
                return;
            }
            column += canvas.putString(row, column, line, runStyle);
        }
    }
}

bool isActivation(::core::tui::KeyEvent const& key) noexcept {
    return ::core::tui::withoutLockKeys(key.modifiers) == ::core::tui::Modifier::None &&
           (key.key == ::core::tui::KeyCode::Enter || key.codepoint == U' ');
}

// A subtree whose root is not actionable has no actionable widget in it, so the walk does not descend into it.
void collectFocusable(WidgetBase& root, std::vector<::core::tui::Component*>& out) {
    struct Pending {
        WidgetBase* widget;
        bool entered;  ///< Whether the widgets in it are listed, and it comes after them.
    };
    std::vector<Pending> pending{{.widget = &root, .entered = false}};
    while (!pending.empty()) {
        auto const [widget, entered] = pending.back();
        pending.pop_back();
        if (entered) {
            out.push_back(&widget->view());
            continue;
        }
        if (!widget->actionable()) {
            continue;
        }
        if (widget->wantsFocus()) {
            if (widget->focusesLast()) {
                pending.push_back({.widget = widget, .entered = true});
            } else {
                out.push_back(&widget->view());
            }
        }
        if (auto const* const container = dynamic_cast<ContainerBase const*>(widget)) {
            for (WidgetBase* const child : container->children() | std::views::reverse) {
                pending.push_back({.widget = child, .entered = false});
            }
        }
    }
}

void forgetDrawnBounds(::core::tui::Component& top) {
    auto const below = top.children();
    std::vector<::core::tui::Component*> pending{below.begin(), below.end()};
    while (!pending.empty()) {
        auto* const component = pending.back();
        pending.pop_back();
        component->setScreenBounds({});
        auto const children = component->children();
        pending.insert(pending.end(), children.begin(), children.end());
    }
}

bool isWithin(::core::tui::Component const* node, ::core::tui::Component const& root) noexcept {
    for (; node != nullptr; node = node->parent()) {
        if (node == &root) {
            return true;
        }
    }
    return false;
}

void attach(Context& context, ui::ContainerWidget* parent, WidgetBase& widget) {
    if (parent == nullptr) {
        context.roots.push_back(&widget);
        context.screen->root().addChild(widget.view(),
                                        ::core::tui::LayoutParams{.area = context.screen->viewportArea()});
        return;
    }
    ContainerBase::of(*parent).attach(widget);
}

::core::tui::Point centredIn(::core::tui::Screen const& screen, ::core::tui::Size size) {
    auto const area = screen.viewportArea();
    return {.x = area.x + std::max(0, (area.width - size.width) / 2),
            .y = area.y + std::max(0, (area.height - size.height) / 2)};
}

namespace {

// Reports the ranges of @p tables, skipping one a handler destroyed meanwhile. The watches are removed on every exit,
// a throwing handler's included.
void reportWindowRanges(Context& context, std::vector<TableImpl*> const& tables) {
    std::vector<WidgetBase*> alive(tables.begin(), tables.end());
    for (auto& each : alive) {
        context.watches.push_back(&each);
    }
    auto const unwatch = [&context, &alive] {
        for (auto& each : alive) {
            std::erase(context.watches, &each);
        }
    };
    try {
        for (std::size_t i = 0; i < tables.size(); ++i) {
            // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access): `i` is the loop index over `alive`
            if (alive[i] != nullptr) {
                // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access): `tables` is built beside `alive` with one entry each, and `i` is the loop index over `alive`
                tables[i]->reportRanges();
            }
        }
    } catch (...) {
        unwatch();
        throw;
    }
    unwatch();
}

}  // namespace

void blankCutCells(::core::tui::Buffer& buffer, ::core::tui::Rect area) {
    for (int row = area.y; row < area.y + area.height; ++row) {
        if (auto* const before = buffer.cellAt({.x = area.x - 1, .y = row}); before != nullptr && before->width == 2) {
            before->reset(before->style);
        }
        if (auto* const after = buffer.cellAt({.x = area.x + area.width, .y = row});
            after != nullptr && after->isContinuation()) {
            after->reset(after->style);
        }
    }
}

// A root view's own bounds are enough: hit-testing descends only into a view whose bounds hold the point, and a
// root that is drawn empties those of its descendants itself (see View). A frame is no widget's view, so its
// descendants are emptied here.
void fit(Context& context) {
    auto& screen = *context.screen;
    if (context.pressed != nullptr && screen.pointerCapture() != &context.pressed->view()) {
        context.endPress();
    }
    context.reportEndedPresses();
    for (auto* const table : std::vector<TableImpl*>{context.focusedTables}) {
        table->noteFocus();
    }
    // The rows and columns a table's last frame found in view, reported before any size is asked: the mount realizes
    // them here, outside a frame's drawing. The list is taken first, so a report that asks for another frame adds
    // its table for that frame. Each table taken is watched: a report's handler may destroy another one still to come,
    // which is then skipped.
    reportWindowRanges(context, std::exchange(context.windowTables, {}));
    // Before any size is asked: what a span lifts or covers decides its table's rows' heights. Planning may drop the
    // table from the list, so the loop walks a copy.
    for (auto* const table : std::vector<TableImpl*>{context.spanTables}) {
        table->planSpans();
    }
    // Several roots share the screen as a column, in the order they were made: each takes the height it asks for,
    // and the last shown one what is left. A single root takes the whole screen.
    auto const area = screen.viewportArea();
    WidgetBase const* last = nullptr;
    for (auto* root : context.roots) {
        if (root->shown()) {
            last = root;
        }
    }
    int top = area.y;
    for (auto* root : context.roots) {
        auto& view = root->view();
        int const room = std::max(0, area.y + area.height - top);
        int height = root->shown() ? std::min(room, requestedSize(*root).height) : 0;
        if (root == last) {
            height = room;
        }
        view.setArea({.x = area.x, .y = top, .width = area.width, .height = height});
        view.setScreenBounds({});
        top += height;
    }
    countSpinners(context);
    for (auto* dialog : context.openDialogs) {
        auto& frame = dialog->host();
        frame.setScreenBounds({});
        forgetDrawnBounds(frame);
        auto const* const overlay = dialog->overlay();
        screen.positionOverlay(
            frame, overlay != nullptr ? overlay->framePosition() : centredIn(screen, frame.preferredSize()));
    }
    context.targetsChanged();
}

void countSpinners(Context& context) {
    context.activeBusy = static_cast<std::size_t>(
        std::ranges::count_if(context.busy, [](WidgetBase const* busy) { return busy->displayed(); }));
}

ContainerBase* activeDialog(Context const& context) {
    for (auto* dialog : context.openDialogs | std::views::reverse) {
        if (dialog->host().visible()) {
            return dialog;
        }
    }
    return nullptr;
}

// core::tui's own focusNext walks its child lists, which keep attach order (see ContainerBase), and knows nothing
// of overlays; Tab follows morph's order instead.
void moveFocus(Context& context, Direction direction) {
    auto* const dialog = activeDialog(context);
    std::vector<::core::tui::Component*> order;
    if (dialog != nullptr) {
        collectFocusable(*dialog, order);
        if (WidgetBase* const target = dialog->tabTarget()) {
            collectFocusable(*target, order);
        }
    } else {
        for (auto* root : context.roots) {
            collectFocusable(*root, order);
        }
    }
    if (order.empty()) {
        if (dialog != nullptr) {
            enterDialog(context);
        }
        return;
    }
    auto const current = std::ranges::find(order, context.screen->focusedComponent());
    auto target = order.begin();
    if (direction == Direction::Forward) {
        if (current != order.end() && std::next(current) != order.end()) {
            target = std::next(current);
        }
    } else if (current == order.end() || current == order.begin()) {
        target = std::prev(order.end());
    } else {
        target = std::prev(current);
    }
    static_cast<void>(focusWidget(context, context.ownerOf(*target)));
}

namespace {

/// Clears the focus, which runs the old focus's blur, and returns @p watched, or null when that destroyed it.
WidgetBase* blurWatching(Context& context, WidgetBase* watched) {
    WidgetBase* alive = watched;
    context.watches.push_back(&alive);
    context.screen->setFocus(nullptr);
    std::erase(context.watches, &alive);
    return alive;
}

}  // namespace

// Focusing after the blur runs no handler: only a view losing the focus does.
void enterDialog(Context& context) {
    auto* const screen = context.screen;
    screen->setFocus(nullptr);
    auto* const dialog = activeDialog(context);
    if (dialog == nullptr) {
        return;
    }
    std::vector<::core::tui::Component*> order;
    collectFocusable(*dialog, order);
    screen->setFocus(order.empty() ? &dialog->host() : order.front());
}

bool focusWidget(Context& context, WidgetBase* target) {
    auto* const screen = context.screen;
    if (target != nullptr && screen->focusedComponent() == &target->view()) {
        return true;
    }
    // One that cannot take the focus leaves it where it is.
    if (target != nullptr && (!target->focusable() || target->blockedByDialog())) {
        return false;
    }
    auto* const alive = blurWatching(context, target);
    if (alive == nullptr || !alive->focusable()) {
        return false;
    }
    screen->setFocus(&alive->view());
    return true;
}

bool focusPopup(Context& context, WidgetBase& owner, ::core::tui::Component& popup) {
    auto* const screen = context.screen;
    if (screen->focusedComponent() == &popup) {
        return true;
    }
    auto* const alive = blurWatching(context, &owner);
    if (alive == nullptr || !alive->actionable() || !screen->isOverlayVisible(popup)) {
        return false;
    }
    screen->setFocus(&popup);
    return true;
}

// The widget leaves the list before it is asked, so a widget that would not take itself off cannot loop this.
void closeUnreachablePopups(Context& context) {
    for (;;) {
        auto const found =
            std::ranges::find_if(context.popups, [](WidgetBase const* owner) { return !owner->actionable(); });
        if (found == context.popups.end()) {
            return;
        }
        auto* const owner = *found;
        context.popups.erase(found);
        owner->closePopup();
    }
}

}  // namespace morph::tui::detail
