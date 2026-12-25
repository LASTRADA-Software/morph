// SPDX-License-Identifier: Apache-2.0

#include <QCoreApplication>
#include <QDebug>
#include <QEvent>
#include <QEventPoint>
#include <QKeyEvent>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRectF>
#include <QVariant>
#include <algorithm>
#include <cstddef>
#include <functional>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "qt_quick/keys.hpp"
#include "qt_quick/kinds.hpp"

namespace morph::qt_quick::detail {

namespace {

// Depth first: the items Tab stops at, shown and enabled.
// NOLINTNEXTLINE(misc-no-recursion): an item tree, walked down.
void collectTabStops(QQuickItem const& item, std::vector<QQuickItem*>& out) {
    // NOLINTNEXTLINE(misc-const-correctness): the item goes into a vector of non-const items, so its pointee stays non-const.
    for (QQuickItem* const child : item.childItems()) {
        if (!child->isVisible() || !child->isEnabled()) {
            continue;
        }
        if (child->activeFocusOnTab()) {
            out.push_back(child);
        }
        collectTabStops(*child, out);
    }
}

// Where a view of @p extent at @p offset scrolls to so that @p size from @p start on is inside it. What is longer than
// the view shows its start: scrolling to its far edge would leave the near one out of view.
qreal scrolledTo(qreal offset, qreal extent, qreal start, qreal size) {
    if (start < offset || size > extent) {
        return start;
    }
    return start + size > offset + extent ? start + size - extent : offset;
}

// Scrolls every flickable around @p target, the innermost first, until the target's box is inside its viewport: any
// of them can be the one that hides it. The box is taken again for each, since the one before may have moved it.
void scrollIntoView(QQuickItem const& target) {
    for (QQuickItem* outer = target.parentItem(); outer != nullptr; outer = outer->parentItem()) {
        if (!outer->inherits("QQuickFlickable")) {
            continue;
        }
        QQuickItem const* const content = outer->property("contentItem").value<QQuickItem*>();
        if (content == nullptr) {
            continue;
        }
        QRectF const box = target.mapRectToItem(content, QRectF{0, 0, target.width(), target.height()});
        outer->setProperty("contentY",
                           scrolledTo(outer->property("contentY").toReal(), outer->height(), box.top(), box.height()));
        outer->setProperty("contentX",
                           scrolledTo(outer->property("contentX").toReal(), outer->width(), box.left(), box.width()));
    }
}

// Whether @p item is in a popup, whose items the window's overlay holds.
bool inPopup(QQuickItem const* item) {
    for (; item != nullptr; item = item->parentItem()) {
        if (item->inherits("QQuickOverlay")) {
            return true;
        }
    }
    return false;
}

// Whether @p item is a MorphWidget, which declares `chords`.
bool declaresChords(QQuickItem const& item) { return item.metaObject()->indexOfProperty("chords") >= 0; }

// Depth first: every item under @p item.
// NOLINTNEXTLINE(misc-no-recursion): an item tree, walked down.
void collectItems(QQuickItem const& item, std::vector<QQuickItem*>& out) {
    // NOLINTNEXTLINE(misc-const-correctness): the item goes into a vector of non-const items, so its pointee stays non-const.
    for (QQuickItem* const child : item.childItems()) {
        out.push_back(child);
        collectItems(*child, out);
    }
}

// Offers @p event to @p focused and then to each ancestor, as the window would, and says whether one took it. The
// event is delivered as a copy that starts accepted, which is how an item's `keyPressEvent` is entered: it ignores the
// copy when the key means nothing to it.
bool takenByControl(QQuickItem* focused, QKeyEvent const& event) {
    for (QQuickItem* at = focused; at != nullptr; at = at->parentItem()) {
        QKeyEvent offered{event.type(), event.key(),          event.modifiers(),
                          event.text(), event.isAutoRepeat(), static_cast<ushort>(event.count())};
        QCoreApplication::sendEvent(at, &offered);
        if (offered.isAccepted()) {
            return true;
        }
    }
    return false;
}

// Takes every pointer handler outside @p layer off a press that an item of @p layer took. An item that takes a press
// stops the items beneath it but not their handlers, which would select, open or drag what the layer covers.
void keepWithin(QQuickItem const& layer, QPointerEvent& event) {
    auto const inside = [&layer](QObject const* object) {
        while (object != nullptr && qobject_cast<QQuickItem const*>(object) == nullptr) {
            object = object->parent();
        }
        auto const* const item = qobject_cast<QQuickItem const*>(object);
        return item != nullptr && (item == &layer || layer.isAncestorOf(item));
    };
    for (QEventPoint const& point : event.points()) {
        if (!inside(event.exclusiveGrabber(point))) {
            continue;
        }
        for (QPointer<QObject> const& grabber : event.passiveGrabbers(point)) {
            if (grabber != nullptr && !inside(grabber)) {
                event.removePassiveGrabber(point, grabber);
            }
        }
    }
}

}  // namespace

// The window's filter while the spotlight is open: keys reach the spotlight before the focused item, and a press on
// the scrim or the card reaches nothing beneath them.
class SpotlightImpl::Filter final : public QObject {
public:
    explicit Filter(SpotlightImpl& owner) : _owner{&owner} {}

    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->type() == QEvent::KeyPress) {
            return _owner->filterKey(
                *static_cast<QKeyEvent*>(event));  // NOLINT(cppcoreguidelines-pro-type-static-cast-downcast)
        }
        if (event->isPointerEvent() && event->type() != QEvent::Wheel && !_delivering) {
            auto* const pointer =
                static_cast<QPointerEvent*>(event);  // NOLINT(cppcoreguidelines-pro-type-static-cast-downcast)
            if (pointer->isBeginEvent() || event->type() == QEvent::TouchUpdate) {
                return deliverPress(*watched, *pointer);
            }
        }
        return QObject::eventFilter(watched, event);
    }

private:
    // Delivers @p event to @p window here, so that what grabbed it can be read before the next event. A press can end
    // the tour, and with it this filter.
    bool deliverPress(QObject& window, QPointerEvent& event) {
        QPointer<Filter> const self{this};
        QPointer<QQuickItem> const layer = _owner->layerItem();
        _delivering = true;
        QCoreApplication::sendEvent(&window, &event);
        if (self != nullptr) {
            _delivering = false;
        }
        if (layer != nullptr) {
            keepWithin(*layer, event);
        }
        return true;
    }

    SpotlightImpl* _owner;
    // Whether `deliverPress` is sending an event, which this filter then lets through.
    bool _delivering = false;
};

SpotlightImpl::SpotlightImpl(Context& context, ui::ContainerWidget* parent)
    : ContainerItemWidget{context, QStringLiteral("MorphSpotlight"), parent},
      _filter{std::make_unique<Filter>(*this)},
      _listener{context.widgets().listen([this] {
          resolve();
          track();
      })} {}  // NOLINT(readability-trailing-comma)

SpotlightImpl::~SpotlightImpl() {
    context().widgets().unlisten(_listener);
    for (QMetaObject::Connection const& connection : _watching) {
        QObject::disconnect(connection);
    }
    QObject::disconnect(_frames);
    if (_window != nullptr) {
        _window->removeEventFilter(_filter.get());
    }
}

void SpotlightImpl::setOpen(bool open) {
    if (open == _open) {
        return;
    }
    _open = open;
    write("open", open);
    if (open) {
        _window = item() != nullptr ? item()->window() : nullptr;
        if (_window != nullptr) {
            _restore = _window->activeFocusItem();
            _window->installEventFilter(_filter.get());
            _frames = QObject::connect(_window, &QQuickWindow::afterAnimating, _filter.get(), [this] { track(); });
        }
        _scrollPending = true;
        resolve();
        track();
        focusCard();
        return;
    }
    if (_window != nullptr) {
        _window->removeEventFilter(_filter.get());
    }
    QObject::disconnect(_frames);
    QPointer<QQuickWindow> const window = _window;
    _window.clear();
    restoreFocus(window);
    _restore.clear();
}

QQuickItem* SpotlightImpl::layerItem() const {
    auto const* const card = qobject_cast<QQuickItem*>(part("card"));
    return card != nullptr ? card->parentItem() : nullptr;
}

// Back to what had the focus before the tour, unless the tour ended where that is hidden or disabled: a field there
// would take what is typed unseen. The focus then goes to the first Tab stop of what is shown.
void SpotlightImpl::restoreFocus(QQuickWindow const* window) {
    if (_restore != nullptr && _restore->isVisible() && _restore->isEnabled()) {
        _restore->forceActiveFocus(Qt::OtherFocusReason);
        return;
    }
    if (window == nullptr) {
        return;
    }
    std::vector<QQuickItem*> stops;
    collectTabStops(*window->contentItem(), stops);
    if (!stops.empty()) {
        stops.front()->forceActiveFocus(Qt::OtherFocusReason);
    }
}

void SpotlightImpl::setTarget(std::optional<std::string> testId) {
    _target = testId ? std::optional<QString>{toQString(*testId)} : std::nullopt;
    resolve();
    track();
}

void SpotlightImpl::resolve() {
    if (_resolving) {
        return;
    }
    _resolving = true;
    for (QMetaObject::Connection const& connection : _watching) {
        QObject::disconnect(connection);
    }
    _watching.clear();
    ItemBase* found = nullptr;
    auto const* const card = qobject_cast<QQuickItem*>(part("card"));
    if (_target) {
        for (ItemBase* const candidate : context().widgets().carrying(*_target)) {
            QQuickItem const* const hit = candidate->item();
            if (hit == nullptr || candidate == this || (card != nullptr && card->isAncestorOf(hit))) {
                continue;
            }
            // Its effective visibility: a hidden container around it, or a tab page not selected, hides it too.
            _watching.push_back(QObject::connect(hit, &QQuickItem::visibleChanged, _filter.get(), [this] {
                resolve();
                track();
            }));
            if (found == nullptr && hit->isVisible()) {
                found = candidate;
            }
        }
    }
    bool const was = _ringed != nullptr;
    if (found != _ringed) {
        _scrollPending = true;
    }
    _ringed = found;
    write("ringed", found != nullptr);
    _resolving = false;
    if ((found != nullptr) != was && _onChanged) {
        auto const handler = _onChanged;
        handler(found != nullptr);
    }
}

void SpotlightImpl::track() {
    if (!_open || _ringed == nullptr || _ringed->item() == nullptr) {
        return;
    }
    QQuickItem const& target = *_ringed->item();
    // Once per target, when it has a box: a frame-by-frame scroll would fight the person scrolling the page.
    if (_scrollPending && target.height() > 0 && target.width() > 0) {
        _scrollPending = false;
        scrollIntoView(target);
    }
    write("cutout", target.mapRectToScene(QRectF{0, 0, target.width(), target.height()}));
}

std::vector<QQuickItem*> SpotlightImpl::tabChain() const {
    std::vector<QQuickItem*> chain;
    if (auto const* const content = qobject_cast<QQuickItem*>(part("content"))) {
        collectTabStops(*content, chain);
    }
    if (_targetFocusable && _ringed != nullptr && _ringed->focusTarget() != nullptr) {
        chain.push_back(_ringed->focusTarget());
    }
    return chain;
}

void SpotlightImpl::focusCard() {
    std::vector<QQuickItem*> const chain = tabChain();
    if (!chain.empty()) {
        chain.front()->forceActiveFocus(Qt::TabFocusReason);
    } else if (auto* const content = qobject_cast<QQuickItem*>(part("content"))) {
        content->forceActiveFocus(Qt::OtherFocusReason);
    }
}

void SpotlightImpl::cycleFocus(bool forward) {
    std::vector<QQuickItem*> const chain = tabChain();
    if (chain.empty() || _window == nullptr) {
        return;
    }
    QQuickItem const* const focused = _window->activeFocusItem();
    auto const inChain = std::ranges::find_if(chain, [focused](QQuickItem const* item) {
        return focused != nullptr && (item == focused || item->isAncestorOf(focused));
    });
    std::size_t const count = chain.size();
    std::size_t next = forward ? 0 : count - 1;
    if (inChain != chain.end()) {
        auto const index = static_cast<std::size_t>(std::distance(chain.begin(), inChain));
        next = forward ? (index + 1) % count : (index + count - 1) % count;
    }
    chain.at(next)->forceActiveFocus(forward ? Qt::TabFocusReason : Qt::BacktabFocusReason);
}

bool SpotlightImpl::filterKey(QKeyEvent const& event) {
    auto const* const content = qobject_cast<QQuickItem*>(part("content"));
    if (content == nullptr) {
        return false;
    }
    int const key = event.key();
    if (key == Qt::Key_Tab || key == Qt::Key_Backtab) {
        // A dialog the ringed target opened lies over the card and keeps Tab among its own fields until it closes.
        if (_window != nullptr && inPopup(_window->activeFocusItem())) {
            return false;
        }
        // The trap holds wherever focus is: a card button that hid, or a click on the page, leaves it elsewhere.
        cycleFocus(key == Qt::Key_Tab && !event.modifiers().testFlag(Qt::ShiftModifier));
        return true;
    }
    // Enter and Space belong to the focused control, whichever it is.
    if (key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Space) {
        return false;
    }
    // Focus outside the card is on the ringed target or on a popup it opened: that control takes the key first, so
    // Escape closes an open menu, and the card's chords run only for a key it left alone.
    QQuickItem* const focused = _window != nullptr ? _window->activeFocusItem() : nullptr;
    if (focused != nullptr && focused != content && !content->isAncestorOf(focused) &&
        takenByControl(focused, event)) {
        return true;
    }
    // The card's widgets, the one holding focus and its ancestors first, then the rest, then the spotlight itself:
    // its chords reach the card whatever has focus.
    std::vector<QQuickItem*> candidates;
    // NOLINTNEXTLINE(misc-const-correctness): the item goes into a vector of non-const items, so its pointee stays non-const.
    for (QQuickItem* at = focused; at != nullptr && at != content->parentItem(); at = at->parentItem()) {
        if (content->isAncestorOf(at)) {
            candidates.push_back(at);
        }
    }
    std::vector<QQuickItem*> everything;
    collectItems(*content, everything);
    candidates.insert(candidates.end(), everything.begin(), everything.end());
    candidates.push_back(item());
    std::vector<QQuickItem*> seen;
    for (QQuickItem* const widget : candidates) {
        if (widget == nullptr || std::ranges::find(seen, widget) != seen.end() || !declaresChords(*widget)) {
            continue;
        }
        seen.push_back(widget);
        if (widget->metaObject()->indexOfMethod("takeChord(int,int)") < 0) {
            qCritical("morph::qt_quick: a MorphWidget in a spotlight has no takeChord(int,int): its chords never run");
            continue;
        }
        bool taken = false;
        QMetaObject::invokeMethod(widget, "takeChord", Qt::DirectConnection, qReturnArg(taken), key,
                                  static_cast<int>(event.modifiers().toInt()));
        if (taken) {
            return true;
        }
    }
    return false;
}

}  // namespace morph::qt_quick::detail
