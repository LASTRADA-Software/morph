// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A modal dialog: an overlay holding its content, which traps focus while open. Escape or a click outside closes it
// and reports a dismissal; `show` opens and closes it without one. As a sheet it fills the window, square, with a head
// row of a dismiss button and the title: a phone has no Escape key and no outside to press.
MorphWidget {
    id: root

    property string title: ""
    // A line under the title, in the head, divided from the body by a rule: the overlay's accessible description.
    property string description: ""
    // The description as runs (`{text, strong, mono, tone}`, each text escaped), which `description` then holds the
    // joined characters of; while there are any, the label shows their markup.
    property var descriptionRuns: []
    property bool sheet: false
    // The label of the dismiss control: the sheet's, or the head's `closeButton`.
    property string dismissLabel: "Close"
    // A muted note trailing on the title's row.
    property string headNote: ""
    // A muted note leading in the footer's row.
    property string footerNote: ""
    // Whether the title's row holds a dismiss control; a sheet's head holds one already.
    property bool closeButton: false
    // Set while C++ opens or closes it, so that is not taken for a dismissal.
    property bool programmatic: false
    readonly property Item content: column
    // Where C++ puts the dialog's footer, under the content: a restyle lays it out where it wants.
    readonly property Item footer: footerArea
    readonly property bool shown: popup.visible

    function show(open: bool) {
        if (popup.visible === open)
            return
        root.programmatic = true
        if (open)
            popup.open()
        else
            popup.close()
        root.programmatic = false
    }

    // Closes it as Escape would.
    function dismiss() {
        if (popup.visible)
            popup.close()
    }

    focusTarget: column
    // A Popup takes no `Accessible` attached property, since it is not an Item, so the content column is the
    // overlay's accessible node: a dialog named by its title, described by its description.
    accessibleItem: contentColumn
    defaultName: title
    defaultRole: Accessible.Dialog
    implicitWidth: 0
    implicitHeight: 0
    // root is only a zero-sized placeholder for the Popup overlay below, which is reparented to the Overlay; without
    // these, MorphWidget's own Layout.preferredWidth/Height (bound from widthKind/heightKind) would make this
    // invisible placeholder claim real space in whatever layout holds the dialog node, independent of the overlay's
    // own on-screen width -- which a document setting `sizing` to get the explicit-width lever below would otherwise
    // trigger silently.
    Layout.preferredWidth: -1
    Layout.fillWidth: false
    Layout.preferredHeight: -1
    Layout.fillHeight: false

    Popup {
        id: popup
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
        onAboutToHide: {
            if (!root.programmatic)
                root.fire("dismiss", undefined)
        }
        // Drawn as the theme's card whatever surface encloses the node, as its content's colours are (the C++ side
        // hands the content the card's scheme).
        padding: Theme.spaceOf(4)
        // The actions stand step 3 from the bottom edge, as the rule above them stands step 3 off them.
        bottomPadding: footerArea.visible ? Theme.spaceOf(3) : Theme.spaceOf(4)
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

        contentItem: ColumnLayout {
            id: contentColumn
            // What a rule's margin adds to the column's spacing to stand step 3 off the item on each side.
            readonly property real ruleMargin: Theme.spaceOf(3) - contentColumn.spacing
            Accessible.role: root.accessibleRole
            Accessible.name: root.accessibleName
            Accessible.description: root.description
            // A document does not know the window size, so the frontend keeps a wide dialog from running past it;
            // Math.min only ever shrinks, it does not stretch a narrow dialog's own natural width up to the cap.
            // contentItem is the Popup's root, not a layout's child, so its own width is set directly, not via a
            // Layout.* attached property (which only affects a layout-managed child, not the layout item itself).
            // With an explicit width, Qt's own resizeContent() only re-asserts contentItem's width from specific
            // trigger points (not from a plain change of contentItem's own implicit size), so this must track the
            // Popup's own availableWidth directly rather than keep deriving from its own (by then stale) implicit
            // size, or later content changes would silently drift out of sync with the pinned width.
            width: root.sheet || root.widthKind === 1
                ? popup.availableWidth
                : Math.min(implicitWidth, (popup.Overlay.overlay?.width ?? implicitWidth) - 4 * Theme.unitWidth)
            // A sheet's content fills the window's height between its head and its footer.
            height: root.sheet ? popup.availableHeight : undefined

            // A sheet's head: the dismiss control, which closes it as Escape does, then the title.
            RowLayout {
                id: sheetHead
                objectName: "sheetHead"
                visible: root.sheet
                Layout.fillWidth: true
                spacing: Theme.spaceOf(2)

                Button {
                    id: dismissButton
                    objectName: "sheetDismiss"
                    flat: true
                    text: root.dismissLabel
                    font: Theme.bodyFont
                    leftPadding: Theme.spaceOf(1)
                    rightPadding: Theme.spaceOf(1)
                    palette.buttonText: Theme.cardScheme.accent
                    contentItem: MorphPlainContent {
                        control: dismissButton
                        color: dismissButton.palette.buttonText
                    }
                    background: MorphButtonBackground {
                        scheme: Theme.cardScheme
                        ghost: true
                        hovered: dismissButton.hovered
                        pressed: dismissButton.down
                        focused: dismissButton.visualFocus
                    }
                    Accessible.name: root.dismissLabel
                    onClicked: popup.close()
                }

                // The title is a document's characters, never markup, and centred on the sheet: the trailing item is
                // as wide as the dismiss button, so the row is balanced and the title is not centred on what the
                // button leaves.
                Label {
                    objectName: "sheetTitle"
                    Layout.fillWidth: true
                    textFormat: Text.PlainText
                    horizontalAlignment: Text.AlignHCenter
                    font: Theme.headingFont
                    color: Theme.cardScheme.text
                    elide: Text.ElideRight
                    text: root.title
                }

                // As wide as the dismiss button so the title stays centred; it holds the head note, which a longer note
                // widens up to a third of the sheet.
                Label {
                    id: sheetNote
                    objectName: "sheetHeadNote"
                    textFormat: Text.PlainText
                    Layout.preferredWidth: Math.max(dismissButton.width, Math.min(implicitWidth, contentColumn.width / 3))
                    horizontalAlignment: Text.AlignRight
                    font: Theme.bodyFont
                    color: Theme.cardScheme.muted
                    elide: Text.ElideRight
                    text: root.headNote
                }
            }

            // The title, with the head note trailing, muted, and the close control after it.
            RowLayout {
                id: titleRow
                objectName: "titleRow"
                visible: !root.sheet && (root.title !== "" || root.headNote !== "" || root.closeButton)
                Layout.fillWidth: true
                spacing: Theme.spaceOf(2)

                Label {
                    textFormat: Text.PlainText
                    id: titleLabel
                    Layout.fillWidth: true
                    font: Theme.headingFont
                    color: Theme.cardScheme.text
                    elide: Text.ElideRight
                    visible: root.title !== ""
                    text: root.title
                }

                Label {
                    id: headNoteLabel
                    objectName: "headNote"
                    textFormat: Text.PlainText
                    Layout.alignment: Qt.AlignRight | Qt.AlignVCenter
                    Layout.fillWidth: root.title === ""
                    horizontalAlignment: Text.AlignRight
                    font: Theme.bodyFont
                    color: Theme.cardScheme.muted
                    elide: Text.ElideRight
                    visible: root.headNote !== ""
                    text: root.headNote
                }

                Button {
                    id: headClose
                    objectName: "headClose"
                    visible: root.closeButton && !root.sheet
                    flat: true
                    text: root.dismissLabel
                    font: Theme.bodyFont
                    leftPadding: Theme.spaceOf(1)
                    rightPadding: Theme.spaceOf(1)
                    palette.buttonText: Theme.cardScheme.accent
                    contentItem: MorphPlainContent {
                        control: headClose
                        color: headClose.palette.buttonText
                    }
                    background: MorphButtonBackground {
                        scheme: Theme.cardScheme
                        ghost: true
                        hovered: headClose.hovered
                        pressed: headClose.down
                        focused: headClose.visualFocus
                    }
                    Accessible.name: root.dismissLabel
                    onClicked: popup.close()
                }
            }

            Label {
                id: descriptionLabel
                objectName: "description"
                textFormat: root.descriptionRuns.length > 0 ? Text.RichText : Text.PlainText
                font: Theme.bodyFont
                color: Theme.cardScheme.muted
                visible: root.description !== ""
                text: root.descriptionRuns.length > 0 ? root.runsHtml(root.descriptionRuns) : root.description
                wrapMode: Text.Wrap
                Layout.fillWidth: true
            }

            // Spans the overlay, edge to edge, under the head: under the description while it shows, and always on
            // a sheet.
            Rectangle {
                id: headRule
                objectName: "headRule"
                visible: root.description !== "" || root.sheet
                color: Theme.dialogRuleShown
                implicitHeight: 1
                Layout.fillWidth: true
                Layout.leftMargin: -popup.leftPadding
                Layout.rightMargin: -popup.rightPadding
                Layout.topMargin: contentColumn.ruleMargin
                Layout.bottomMargin: contentColumn.ruleMargin
            }

            // Only the content between the title and the footer scrolls, so both stay reachable however tall the
            // content is. Capped directly against the window, less what the title and footer and the Popup's own
            // margin already take: the one number nothing else needs to derive circularly from the scroll area's
            // own size, since title and footer are both fixed-height, independent of whatever it does. A ScrollView
            // (not a bare Flickable) correctly lets a plain click on an interactive child pass through to it, rather
            // than being claimed by the scroll gesture's own press handling.
            ScrollView {
                id: scroll
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.maximumHeight: root.sheet
                    ? Infinity
                    : Math.max(0, (popup.Overlay.overlay?.height ?? Infinity) - 4 * Theme.unitHeight -
                               (titleRow.visible ? titleRow.height : 0) - footerArea.height -
                               (footerRule.visible ? footerRule.height + contentColumn.spacing + 2 * contentColumn.ruleMargin : 0) -
                               contentColumn.spacing * 2 - (headRule.visible ? 2 * contentColumn.ruleMargin : 0) -
                               (root.description === "" ? 0 : descriptionLabel.height + headRule.height +
                                                              contentColumn.spacing * 2))
                clip: true
                contentHeight: column.naturalHeight
                // A bar that is hidden still takes the pointer: a scrollable child at the dialog's edge, a virtualized
                // table, would find it in front of its own bar. So the vertical bar exists only while the body
                // overflows, and the column, which takes the available width, never needs a sideways one.
                ScrollBar.vertical.policy: column.naturalHeight > scroll.availableHeight ? ScrollBar.AsNeeded
                                                                                         : ScrollBar.AlwaysOff
                ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

                MorphShareColumn {
                    id: column
                    // Beside the vertical bar while it shows, so it does not draw over the content.
                    width: scroll.availableWidth - (scroll.ScrollBar.vertical.policy === ScrollBar.AlwaysOff
                                                    ? 0 : scroll.ScrollBar.vertical.width)
                    height: column.naturalHeight
                }
            }

            // A hairline above the footer while it holds an action, the divider the cards use between sections.
            Rectangle {
                id: footerRule
                objectName: "footerRule"
                visible: footerArea.visible
                color: Theme.dialogRuleShown
                implicitHeight: 1
                Layout.fillWidth: true
                Layout.leftMargin: -popup.leftPadding
                Layout.rightMargin: -popup.rightPadding
                Layout.topMargin: contentColumn.ruleMargin
                Layout.bottomMargin: contentColumn.ruleMargin
            }

            // Shown while the footer holds something: a layout gives no size to what it hides, so its own
            // implicit size cannot say.
            ColumnLayout {
                id: footerArea
                Layout.fillWidth: true
                // Whether @p child is a footer with something in it. Untyped, because a check against a type declared
                // in QML fails for an object of an engine other than the newest (module_types.hpp); only a footer
                // declares `holding`. Declared here, not on the root, so it is not part of the restyle API.
                function holdsFooter(child: var): bool {
                    return child?.holding === true
                }
                // The footer reads the note from the area it sits in.
                property string footerNote: root.footerNote
                // A sheet's footer fills the sheet's width, so its action is as wide as a thumb needs; the footer
                // reads this from the area it sits in.
                property bool stretchesFooter: root.sheet
                visible: {
                    for (let i = 0; i < footerArea.children.length; ++i) {
                        if (footerArea.holdsFooter(footerArea.children[i]))
                            return true
                    }
                    return false
                }
            }
        }
    }
}
