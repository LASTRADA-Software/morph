// SPDX-License-Identifier: Apache-2.0
import QtQuick
import QtQuick.Controls

// The entries of a popup's list: as tall as they are, and scrolled once the window leaves the popup less room than
// that. The entry the focus moves to is brought into view.
Flickable {
    id: scroll

    // The column that holds the entries, a child of this item.
    required property Item column

    implicitWidth: scroll.column.implicitWidth
    implicitHeight: scroll.column.implicitHeight
    contentWidth: width
    contentHeight: scroll.column.implicitHeight
    boundsBehavior: Flickable.StopAtBounds
    interactive: scroll.contentHeight > scroll.height
    clip: scroll.interactive
    ScrollBar.vertical: MorphScrollBar {
        scheme: Theme.cardScheme
        policy: scroll.interactive ? ScrollBar.AsNeeded : ScrollBar.AlwaysOff
    }

    Connections {
        target: scroll.Window.window
        function onActiveFocusItemChanged() {
            const focused = scroll.Window.activeFocusItem
            for (let at = focused; at; at = at.parent) {
                if (at === scroll.column) {
                    const top = focused.mapToItem(scroll.contentItem, 0, 0).y
                    scroll.contentY = Theme.revealedAt(scroll.contentY, scroll.height, top, focused.height)
                    return
                }
            }
        }
    }
}
