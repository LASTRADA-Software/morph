// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls

// A button that a widget draws for itself: a filter arrow in a header, a menu's `⋯`, a month's arrow, a dismiss. It is
// drawn in the scheme of the widget it belongs to, never in the Qt style's palette, and a plain Return or Enter
// presses it, as Space does.
Button {
    id: button

    // The scheme the button is drawn in.
    property MorphScheme scheme: Theme.themeScheme
    // Drawn with no frame until it is hovered or pressed.
    property bool ghost: true
    property color textColor: button.scheme.text
    // The widget the button is a part of, whose own chords come before the button's keys; null for none. Untyped, because
    // a property typed with a type declared in QML refuses an object of an engine other than the newest
    // (module_types.hpp).
    property var owner: null

    // Presses the button for a plain Return or Enter; one with modifiers goes on to the ancestors' chords.
    function pressedBy(event: var) {
        if (button.owner && button.owner.takeOwnChord(event))
            return
        if ((event.modifiers & ~Qt.KeypadModifier) === Qt.NoModifier)
            button.click()
        else
            event.accepted = false
    }

    font: Theme.controlFontOf(Font.Normal)
    leftPadding: Theme.spaceOf(1)
    rightPadding: Theme.spaceOf(1)
    topPadding: 0
    bottomPadding: 0
    palette.buttonText: button.enabled ? button.textColor : Theme.disabledText
    contentItem: MorphPlainContent {
        control: button
        color: button.palette.buttonText
    }
    background: MorphButtonBackground {
        scheme: button.scheme
        ghost: button.ghost
        square: true
        disabled: !button.enabled
        hovered: button.hovered
        pressed: button.down
        focused: button.visualFocus
    }
    Keys.priority: Keys.BeforeItem
    Keys.onPressed: event => event.accepted = button.owner !== null && button.owner.takeOwnChord(event)
    Keys.onReturnPressed: event => button.pressedBy(event)
    Keys.onEnterPressed: event => button.pressedBy(event)
}
