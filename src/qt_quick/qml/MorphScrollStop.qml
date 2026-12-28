// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Templates as T

// The Tab stop of a scrolled viewport that shows nothing the keyboard can be on: while `view` has more content than
// room and nothing in it takes the focus, Tab stops here, and the arrows, PageUp, PageDown, Home and End move the view.
// A key that cannot move it goes on to the widgets around. It lies behind the viewport and takes no pointer events.
//
// Whether something inside takes the focus is asked as the focus arrives, and the focus then goes on the way it came:
// what the content holds, and what of it is enabled, changes without a signal this could bind to.
T.Control {
    id: root
    objectName: "scrollStop"

    required property Flickable view
    // The widget the viewport belongs to, whose scheme and chords these are. Untyped, because a property typed with a
    // type declared in QML refuses an object of an engine other than the newest (module_types.hpp).
    required property var owner

    readonly property real roomX: Math.max(0, root.view.contentWidth - root.view.width)
    readonly property real roomY: Math.max(0, root.view.contentHeight - root.view.height)
    // Under half a pixel is layout rounding.
    readonly property bool moves: root.roomX > 0.5 || root.roomY > 0.5

    z: -1
    activeFocusOnTab: root.moves

    Accessible.role: Accessible.Pane
    Accessible.name: root.owner.accessibleName
    Accessible.ignored: !root.moves

    // The control the focus goes on to, or null when nothing in the viewport takes it. The stop is beside the viewport
    // in the chain, so the neighbour on one side is inside whenever anything is.
    function inside(): Item {
        for (const forward of [true, false]) {
            const next = root.nextItemInFocusChain(forward)
            for (let at = next; at; at = at.parent) {
                if (at === root.view)
                    return next
            }
        }
        return null
    }

    onActiveFocusChanged: {
        if (!root.activeFocus || root.inside() === null)
            return
        const back = root.focusReason === Qt.BacktabFocusReason
        const next = root.nextItemInFocusChain(!back)
        if (next && next !== root)
            next.forceActiveFocus(back ? Qt.BacktabFocusReason : Qt.TabFocusReason)
    }

    // Moves the view by the key; whether it moved.
    function takeKey(event: var): bool {
        if ((event.modifiers & ~Qt.KeypadModifier) !== Qt.NoModifier)
            return false
        const page = Math.max(Theme.unitHeight, root.view.height - Theme.unitHeight)
        let x = root.view.contentX
        let y = root.view.contentY
        // The ends and the pages of a view that moves along one axis are that axis'.
        const down = root.roomY > 0.5
        switch (event.key) {
        case Qt.Key_Up:
            y -= Theme.unitHeight
            break
        case Qt.Key_Down:
            y += Theme.unitHeight
            break
        case Qt.Key_Left:
            x -= Theme.unitHeight
            break
        case Qt.Key_Right:
            x += Theme.unitHeight
            break
        case Qt.Key_PageUp:
            down ? y -= page : x -= root.view.width - Theme.unitWidth
            break
        case Qt.Key_PageDown:
            down ? y += page : x += root.view.width - Theme.unitWidth
            break
        case Qt.Key_Home:
            down ? y = 0 : x = 0
            break
        case Qt.Key_End:
            down ? y = root.roomY : x = root.roomX
            break
        default:
            return false
        }
        x = Math.max(0, Math.min(x, root.roomX))
        y = Math.max(0, Math.min(y, root.roomY))
        if (Math.abs(x - root.view.contentX) < 0.5 && Math.abs(y - root.view.contentY) < 0.5)
            return false
        root.view.contentX = x
        root.view.contentY = y
        return true
    }

    Keys.onPressed: event => {
        event.accepted = root.owner.takeOwnChord(event) || root.takeKey(event)
    }

    // Where the focus is, over the content.
    Rectangle {
        objectName: "scrollFocus"
        parent: root.parent
        anchors.fill: root
        z: 1
        visible: root.activeFocus
        color: "transparent"
        border.width: 2
        border.color: root.owner.scheme.focus
    }
}
