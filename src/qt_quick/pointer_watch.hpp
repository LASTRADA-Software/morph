// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <QEvent>
#include <QInputDevice>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QPointerEvent>
#include <QPointingDevice>
#include <QQuickItem>
#include <QQuickWindow>
#include <QtGlobal>
#include <algorithm>
#include <functional>
#include <string>
#include <utility>

namespace morph::qt_quick::detail {

/// What the user points with in an item's window: `coarse` for a finger, `fine` for a mouse or a pen. The last press
/// decides, and a change is told once everything is let go again, so that nothing moves under a finger or a held
/// button. It also tells of each key and press before the window's items get it.
class PointerWatch final : public QObject {
public:
    /// @param item      The item whose window is watched, now and after it moves to another.
    /// @param onChanged Told of each change, on the next turn of the event loop.
    /// @param onAct     Called with the window for each key and each press the user makes in it, before it is handled.
    PointerWatch(QQuickItem& item, std::function<void()> onChanged, std::function<void(QQuickWindow&)> onAct)
        : _onChanged{std::move(onChanged)}, _onAct{std::move(onAct)} {
        follow(item.window());
        QObject::connect(&item, &QQuickItem::windowChanged, this, [this](QQuickWindow* window) { follow(window); });
    }

    /// The kind last told: before the first press, what the devices are.
    [[nodiscard]] std::string pointer() const { return _coarse ? "coarse" : "fine"; }

    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->isPointerEvent()) {
            auto const& pointer =
                static_cast<QPointerEvent const&>(*event);  // NOLINT(*-pro-type-static-cast-downcast): just asked
            see(pointer);
            if (pointer.isBeginEvent()) {
                act();
            }
        } else if (event->type() == QEvent::KeyPress) {
            act();
        }
        return QObject::eventFilter(watched, event);
    }

private:
    // Without a press yet: a device with a touch screen and nothing finer is used by finger.
    static bool touchOnly() {
#if defined(Q_OS_ANDROID) || defined(Q_OS_IOS)
        return true;
#else
        auto const has = [](QInputDevice::DeviceType type) {
            return std::ranges::any_of(QInputDevice::devices(),
                                       [type](QInputDevice const* device) { return device->type() == type; });
        };
        return has(QInputDevice::DeviceType::TouchScreen) && !has(QInputDevice::DeviceType::Mouse) &&
               !has(QInputDevice::DeviceType::TouchPad);
#endif
    }

    void follow(QQuickWindow* window) {
        if (_window != nullptr) {
            _window->removeEventFilter(this);
        }
        _window = window;
        if (window != nullptr) {
            window->installEventFilter(this);
        }
    }

    void see(QPointerEvent const& event) {
        QPointingDevice const* const device = event.pointingDevice();
        // A wheel is not a press, and hovering is not one either.
        if (event.type() == QEvent::Wheel || device == nullptr) {
            return;
        }
        if (event.isBeginEvent()) {
            // A mouse event Qt makes up from a touch names the touch screen as its device.
            _pressed = device->type() == QInputDevice::DeviceType::TouchScreen;
            return;
        }
        if (event.isEndEvent() && _pressed != _coarse) {
            QMetaObject::invokeMethod(this, [this] { tell(); }, Qt::QueuedConnection);
        }
    }

    void act() const {
        if (_window != nullptr) {
            _onAct(*_window);
        }
    }

    void tell() {
        if (std::exchange(_coarse, _pressed) != _pressed) {
            _onChanged();
        }
    }

    std::function<void()> _onChanged;
    std::function<void(QQuickWindow&)> _onAct;
    QPointer<QQuickWindow> _window;
    bool _coarse = touchOnly();
    // What the last press was made with.
    bool _pressed = _coarse;
};

}  // namespace morph::qt_quick::detail
