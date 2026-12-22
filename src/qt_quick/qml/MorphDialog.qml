// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls

// A modal dialog: an overlay holding its content, which traps focus while open. As a sheet it fills the window,
// square, with a head row of a dismiss button and the title: a phone has no Escape key and no outside to press.
MorphOverlay {
    id: root

    property bool sheet: false
    readonly property Item content: dialogBody.content
    // Where C++ puts the dialog's footer, under the content: a restyle lays it out where it wants.
    readonly property Item footer: dialogBody.footer
    readonly property bool shown: dialogPopup.visible

    function show(open: bool) {
        dialogBody.show(open)
    }

    function dismiss() {
        dialogBody.dismiss()
    }

    focusTarget: dialogBody.content
    // A Popup takes no `Accessible` attached property, since it is not an Item, so the body is the overlay's
    // accessible node.
    accessibleItem: dialogBody

    Popup {
        id: dialogPopup
        // A sheet is placed in the overlay's own coordinates, at its origin; a centred dialog anchors to it.
        parent: root.sheet ? root.Overlay.overlay : root
        anchors.centerIn: root.sheet ? undefined : Overlay.overlay
        x: 0
        y: 0
        height: root.sheet ? (root.Overlay.overlay?.height ?? 0) : undefined
        margins: root.sheet ? 0 : -1
        modal: true
        // The window behind a dialog is dimmed in `color.scrim`; a sheet fills the window and has nothing to dim.
        Overlay.modal: Rectangle {
            objectName: "scrim"
            color: root.sheet ? "transparent" : Theme.scrim
        }
        focus: true
        closePolicy: root.sheet ? Popup.CloseOnEscape : Popup.CloseOnEscape | Popup.CloseOnPressOutside
        // An explicit width (widthKind Fixed) wins outright over the Popup's own default sizing. The fallback branch
        // evaluates to `undefined`, not a captured number, so it resets rather than sets the Popup's own `hasWidth`
        // state -- a bound value here, even one equal to the Popup's own implicitWidth, would otherwise silently
        // disable QQuickPopupPositioner's window-edge clamping for every dialog, not just ones using the new lever.
        width: root.sheet
            ? (root.Overlay.overlay?.width ?? 0)
            : root.widthKind === 1
                ? Math.min(root.widthAmount * Theme.unitWidth, (Overlay.overlay?.width ?? Infinity) - 4 * Theme.unitWidth)
                : undefined
        // Drawn as the theme's card whatever surface encloses the node, as its content's colours are (the C++ side
        // hands the content the card's scheme).
        padding: Theme.spaceOf(4)
        // The actions stand step 3 from the bottom edge, as the rule above them stands step 3 off them.
        bottomPadding: dialogBody.footer.visible ? Theme.spaceOf(3) : Theme.spaceOf(4)
        background: Rectangle {
            color: Theme.cardScheme.surface
            border.width: 1
            border.color: Theme.cardScheme.border
            radius: root.sheet ? 0 : Theme.radiusCard

            MorphShadow {
                objectName: "dialogShadow"
                visible: !root.sheet
                z: -1
                radius: parent.radius
                offsetX: Theme.dialogShadowShownOffsetX
                offsetY: Theme.dialogShadowShownOffsetY
                blur: Theme.dialogShadowShownBlur
                spread: Theme.dialogShadowShownSpread
                color: Theme.dialogShadowShownColor
            }
        }

        contentItem: MorphOverlayBody {
            id: dialogBody
            owner: root
            popup: dialogPopup
            sheet: root.sheet
            // A document does not know the window size, so the dialog is kept from running past it, less the popup's
            // margin; a sheet's content fills the window's height between its head and its footer.
            heightCap: root.sheet ? Infinity : (dialogPopup.Overlay.overlay?.height ?? Infinity) - 4 * Theme.unitHeight
            // contentItem is the Popup's root, not a layout's child, so its width is set directly. Math.min only
            // shrinks a wide dialog, never stretches a narrow one. With an explicit width, Qt's resizeContent() only
            // re-asserts contentItem's width at specific trigger points, not on a change of its implicit size, so it
            // tracks the Popup's availableWidth rather than its own, by then stale, implicit size.
            width: root.sheet || root.widthKind === 1
                ? dialogPopup.availableWidth
                : Math.min(dialogBody.implicitWidth, (dialogPopup.Overlay.overlay?.width ?? dialogBody.implicitWidth) - 4 * Theme.unitWidth)
            height: root.sheet ? dialogPopup.availableHeight : undefined
        }
    }
}
