// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls

// A modal panel along the start or end edge of the window, with a dialog's rules and body.
MorphOverlay {
    id: root

    // 0 start, 1 end; fixed at creation.
    property int side: 0
    readonly property Item content: drawerBody.content
    // Where C++ puts the drawer's footer, under the content: a restyle lays it out where it wants.
    readonly property Item footer: drawerBody.footer
    readonly property bool shown: drawer.visible

    function show(open: bool) {
        drawerBody.show(open)
    }

    function dismiss() {
        drawerBody.dismiss()
    }

    focusTarget: drawerBody.content
    // A Popup takes no `Accessible` attached property, since it is not an Item, so the body is the overlay's
    // accessible node.
    accessibleItem: drawerBody

    Drawer {
        id: drawer
        edge: root.side === 0 ? Qt.LeftEdge : Qt.RightEdge
        // Interactive, so Escape and a press outside close it; no drag margin, so the user cannot open it by
        // swiping from the edge, which only the document may do.
        interactive: true
        dragMargin: 0
        // Opening and closing are immediate: what the document says is what the window shows, at once.
        enter: Transition {}
        exit: Transition {}
        modal: true
        // The window behind the drawer is dimmed in `color.scrim`.
        Overlay.modal: Rectangle {
            objectName: "scrim"
            color: Theme.scrim
        }
        focus: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        // An explicit width (widthKind Fixed) wins outright over the circular inference below, which reports back
        // roughly the width it was just given rather than what its children need. Capped against the window less a
        // margin either way: Math.min only ever shrinks the natural width down, it does not stretch a narrow drawer
        // up to the cap. The drawer is always the full window height: it is a full-height side panel.
        width: root.widthKind === 1
            ? Math.min(root.widthAmount * Theme.unitWidth, (Overlay.overlay?.width ?? Infinity) - 4 * Theme.unitWidth)
            : Math.min(Math.max(Math.max(drawerBody.content.implicitWidth, drawerBody.footer.implicitWidth) + drawer.leftPadding + drawer.rightPadding, 30 * Theme.unitWidth),
                       (Overlay.overlay?.width ?? Infinity) - 4 * Theme.unitWidth)
        height: Overlay.overlay ? Overlay.overlay.height : 0
        // Drawn as the theme's card whatever surface encloses the node, as its content's colours are (the C++ side
        // hands the content the card's scheme).
        // Each side set itself: the style sets a one-pixel side padding along the edge for its own border line.
        leftPadding: Theme.spaceOf(4)
        rightPadding: Theme.spaceOf(4)
        topPadding: Theme.spaceOf(4)
        // The actions stand step 3 from the bottom edge, as the rule above them stands step 3 off them.
        bottomPadding: drawerBody.footer.visible ? Theme.spaceOf(3) : Theme.spaceOf(4)
        background: Rectangle {
            color: Theme.cardScheme.surface
            border.width: 1
            border.color: Theme.cardScheme.border
            // Square: the drawer lies against the window's edge.

            MorphShadow {
                objectName: "dialogShadow"
                z: -1
                radius: parent.radius
                offsetX: Theme.dialogShadowShownOffsetX
                offsetY: Theme.dialogShadowShownOffsetY
                blur: Theme.dialogShadowShownBlur
                spread: Theme.dialogShadowShownSpread
                color: Theme.dialogShadowShownColor
            }
        }

        // The drawer's height is the window's, so the content scrolls within it and the footer stays on screen.
        contentItem: MorphOverlayBody {
            id: drawerBody
            owner: root
            popup: drawer
            heightCap: drawer.height
        }
    }
}
