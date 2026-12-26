// SPDX-License-Identifier: Apache-2.0
import QtQuick

// A drag that acts when it is let go, and does nothing when it is taken away: a cancelled touch, another item taking
// the pointer. Both end `active`, so the end alone does not tell them apart; the way the handler gives up its grab does.
DragHandler {
    id: drag

    // Where the pointer was pressed and where it was let go, in the parent's coordinates and in the scene's.
    property point pressedAt
    property point releasedAt
    property point releasedAtScene
    // Whether a drag has ended and its grab is still to be given up.
    property bool ending: false

    // The user let the drag go.
    signal dropped

    onActiveChanged: {
        drag.ending = !drag.active
        if (drag.active)
            return
        drag.pressedAt = drag.centroid.pressPosition
        drag.releasedAt = drag.centroid.position
        drag.releasedAtScene = drag.centroid.scenePosition
    }
    onGrabChanged: (transition, eventPoint) => {
        if (!drag.ending || drag.active)
            return
        if (transition === PointerDevice.UngrabExclusive) {
            drag.dropped()
            drag.ending = false
        } else if (transition === PointerDevice.CancelGrabExclusive) {
            drag.ending = false
        }
    }
}
