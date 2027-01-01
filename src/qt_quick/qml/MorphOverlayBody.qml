// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "MorphReveal.js" as Reveal
import QtQuick.Templates as T

// The body a dialog's or a drawer's popup draws, as the theme's card: the head (a sheet's, or the title's row), the
// description and its rule, the scrolling content, and the footer under its rule. Only the content scrolls, so the
// head and the footer stay reachable however tall the content is. It also opens and closes the popup for its owner,
// telling a dismissal from a close C++ asked for.
ColumnLayout {
    id: contentColumn

    // The dialog or drawer, a MorphOverlay. Untyped, because a property typed with a type declared in QML refuses an
    // object of an engine other than the newest (module_types.hpp).
    required property var owner
    required property T.Popup popup
    // Whether it draws a sheet's head, a rule under it, and a footer as wide as the sheet.
    property bool sheet: false
    // The most height the body may take, which caps the scrolling content less the head, the description, the rules
    // and the footer. Each of those has a height of its own, so the cap never derives from the content's.
    property real heightCap: Infinity
    readonly property Item content: column
    readonly property Item footer: footerArea
    // What a rule's margin adds to the column's spacing to stand step 3 off the item on each side.
    readonly property real ruleMargin: Theme.spaceOf(3) - contentColumn.spacing

    // Whether C++ has the overlay open. The popup shows while it does and the owner can be seen: the popup stands in the
    // window's overlay, so a hidden page does not hide it.
    property bool wanted: false

    // Opens or closes the popup without a dismissal.
    function show(open: bool) {
        contentColumn.wanted = open
        contentColumn.settle()
    }
    function settle() {
        const open = contentColumn.wanted && contentColumn.owner.visible
        if (contentColumn.popup.visible === open)
            return
        contentColumn.owner.programmatic = true
        if (open)
            contentColumn.popup.open()
        else
            contentColumn.popup.close()
        contentColumn.owner.programmatic = false
    }
    Connections {
        target: contentColumn.owner
        function onVisibleChanged() {
            contentColumn.settle()
        }
    }
    enabled: contentColumn.owner.enabled

    // Gives the focus to the first control of the content, else of the footer, else to the body, on
    // the stop that scrolls it while it does not fit, unless something in it
    // has the focus: keys go up from the focused item, so a chord of the body runs from the start.
    function focusFirst() {
        for (let at = contentColumn.Window.activeFocusItem; at; at = at.parent) {
            if (at === contentColumn)
                return
        }
        for (const area of [column, footerArea]) {
            const next = area.nextItemInFocusChain(true)
            for (let at = next; at; at = at.parent) {
                if (at === area && next !== area) {
                    next.forceActiveFocus(Qt.TabFocusReason)
                    return
                }
            }
        }
        const rest = scrollStop.moves ? scrollStop : column
        rest.forceActiveFocus(Qt.TabFocusReason)
    }

    // The chords declared on the overlay's own node: the popup's items are not its children, so its own handler never
    // sees their keys.
    Keys.onPressed: event => {
        if (contentColumn.owner.takeOwnChord(event))
            event.accepted = true
        else if (event.key === Qt.Key_Escape)
            contentColumn.giveUpInside()
    }
    // The popup closes on the Escape it gets next: a field inside that was being edited commits nothing by it.
    function giveUpInside() {
        for (let at = contentColumn.Window.activeFocusItem; at; at = at.parent) {
            if (contentColumn.gaveUp(at))
                return
        }
    }
    // Has `item` give up its edit when it is a field. The parameter is untyped because only a field has `giveUpEdit`.
    function gaveUp(item: var): bool {
        if (typeof item.giveUpEdit !== "function")
            return false
        item.giveUpEdit()
        return true
    }

    // Closes the popup as Escape would.
    function dismiss() {
        if (contentColumn.popup.visible)
            contentColumn.popup.close()
    }

    // Escape, a press outside or a dismiss control closes the popup with a dismissal; `show` closes it without one.
    Connections {
        target: contentColumn.popup
        function onAboutToHide() {
            if (contentColumn.owner.programmatic)
                return
            contentColumn.wanted = false
            contentColumn.owner.fire("dismiss", undefined)
        }
        function onOpened() {
            contentColumn.focusFirst()
        }
    }

    Accessible.role: contentColumn.owner.accessibleRole
    Accessible.name: contentColumn.owner.accessibleName
    Accessible.description: contentColumn.owner.description

    // A sheet's head: the dismiss control, which closes it as Escape does, then the title.
    RowLayout {
        id: sheetHead
        objectName: "sheetHead"
        visible: contentColumn.sheet
        Layout.fillWidth: true
        spacing: Theme.spaceOf(2)

        MorphSmallButton {
            id: dismissButton
            objectName: "sheetDismiss"
            owner: contentColumn.owner
            text: contentColumn.owner.dismissLabel
            font: Theme.bodyFont
            scheme: Theme.cardScheme
            textColor: Theme.cardScheme.accent
            Accessible.name: contentColumn.owner.dismissLabel
            onClicked: contentColumn.popup.close()
        }

        // The title is a document's characters, never markup, and centred on the sheet: the trailing item is as wide
        // as the dismiss button, so the row is balanced and the title is not centred on what the button leaves.
        Label {
            objectName: "sheetTitle"
            Layout.fillWidth: true
            textFormat: Text.PlainText
            horizontalAlignment: Text.AlignHCenter
            font: Theme.headingFont
            color: Theme.cardScheme.text
            elide: Text.ElideRight
            text: contentColumn.owner.title
        }

        // As wide as the dismiss button so the title stays centred; it holds the head note, which a longer note
        // widens up to a third of the sheet.
        Label {
            objectName: "sheetHeadNote"
            textFormat: Text.PlainText
            Layout.preferredWidth: Math.max(dismissButton.width, Math.min(implicitWidth, contentColumn.width / 3))
            horizontalAlignment: Text.AlignRight
            font: Theme.bodyFont
            color: Theme.cardScheme.muted
            elide: Text.ElideRight
            text: contentColumn.owner.headNote
        }
    }

    // The title, with the head note trailing, muted, and the close control after it.
    RowLayout {
        id: titleRow
        objectName: "titleRow"
        visible: !contentColumn.sheet && (contentColumn.owner.title !== "" || contentColumn.owner.headNote !== ""
                                          || contentColumn.owner.closeButton)
        Layout.fillWidth: true
        spacing: Theme.spaceOf(2)

        Label {
            textFormat: Text.PlainText
            Layout.fillWidth: true
            font: Theme.headingFont
            color: Theme.cardScheme.text
            elide: Text.ElideRight
            visible: contentColumn.owner.title !== ""
            text: contentColumn.owner.title
        }

        Label {
            objectName: "headNote"
            textFormat: Text.PlainText
            Layout.alignment: Qt.AlignRight | Qt.AlignVCenter
            Layout.fillWidth: contentColumn.owner.title === ""
            horizontalAlignment: Text.AlignRight
            font: Theme.bodyFont
            color: Theme.cardScheme.muted
            elide: Text.ElideRight
            visible: contentColumn.owner.headNote !== ""
            text: contentColumn.owner.headNote
        }

        MorphSmallButton {
            id: headClose
            objectName: "headClose"
            owner: contentColumn.owner
            visible: contentColumn.owner.closeButton && !contentColumn.sheet
            text: contentColumn.owner.dismissLabel
            font: Theme.bodyFont
            scheme: Theme.cardScheme
            textColor: Theme.cardScheme.accent
            Accessible.name: contentColumn.owner.dismissLabel
            onClicked: contentColumn.popup.close()
        }
    }

    Label {
        id: descriptionLabel
        // The body reads it as its description; its own text is markup while it has runs.
        Accessible.ignored: true
        objectName: "description"
        textFormat: contentColumn.owner.descriptionRuns.length > 0 ? Text.RichText : Text.PlainText
        font: Theme.bodyFont
        color: Theme.cardScheme.muted
        visible: contentColumn.owner.description !== ""
        text: contentColumn.owner.descriptionRuns.length > 0 ? contentColumn.owner.runsHtml(contentColumn.owner.descriptionRuns)
                                                             : contentColumn.owner.description
        wrapMode: Text.Wrap
        Layout.fillWidth: true
    }

    // Spans the overlay, edge to edge, under the head: under the description while it shows, and always on a sheet.
    Rectangle {
        id: headRule
        objectName: "headRule"
        visible: contentColumn.owner.description !== "" || contentColumn.sheet
        color: Theme.dialogRuleShown
        implicitHeight: 1
        Layout.fillWidth: true
        Layout.leftMargin: -contentColumn.popup.leftPadding
        Layout.rightMargin: -contentColumn.popup.rightPadding
        Layout.topMargin: contentColumn.ruleMargin
        Layout.bottomMargin: contentColumn.ruleMargin
    }

    // A ScrollView, not a bare Flickable, lets a plain click on an interactive child pass through to it rather than
    // being claimed by the scroll gesture's own press handling.
    ScrollView {
        id: scroll

        // Content the keyboard can be nowhere in is moved from here. The view lays its background out over itself.
        background: MorphScrollStop {
            id: scrollStop
            view: scroll.contentItem as Flickable
            owner: contentColumn.owner
        }

        // Scrolls so that the rectangle at (`x`, `y`) of size `width` by `height`, in `item`'s own coordinates and with
        // `item` somewhere inside the body, is in view.
        function revealRect(item: Item, x: real, y: real, width: real, height: real) {
            const view = scroll.contentItem as Flickable
            for (let up = item; view && up; up = up.parent) {
                if (up === column) {
                    const at = Theme.revealedAt(view.contentY, view.height, item.mapToItem(column, x, y).y, height)
                    view.contentY = Math.max(0, Math.min(at, column.naturalHeight - view.height))
                    return
                }
            }
        }
        Connections {
            target: scroll.Window.window
            function onActiveFocusItemChanged() {
                Reveal.follow(scroll, scroll.Window.activeFocusItem)
            }
        }

        Layout.fillWidth: true
        Layout.fillHeight: true
        Layout.maximumHeight: Math.max(0, contentColumn.heightCap - (titleRow.visible ? titleRow.height : 0) - footerArea.height -
                                          (footerRule.visible ? footerRule.height + contentColumn.spacing + 2 * contentColumn.ruleMargin : 0) -
                                          contentColumn.spacing * 2 - (headRule.visible ? 2 * contentColumn.ruleMargin : 0) -
                                          (contentColumn.owner.description === "" ? 0 : descriptionLabel.height + headRule.height +
                                                                                        contentColumn.spacing * 2))
        clip: true
        contentHeight: column.naturalHeight
        // A bar that is hidden still takes the pointer: a scrollable child at the overlay's edge, a virtualized table,
        // would find it in front of its own bar. So the vertical bar exists only while the body overflows, and the
        // column, which takes the available width, never needs a sideways one.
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
        Layout.leftMargin: -contentColumn.popup.leftPadding
        Layout.rightMargin: -contentColumn.popup.rightPadding
        Layout.topMargin: contentColumn.ruleMargin
        Layout.bottomMargin: contentColumn.ruleMargin
    }

    // Shown while the footer holds something: a layout gives no size to what it hides, so its own implicit size
    // cannot say.
    ColumnLayout {
        id: footerArea
        Layout.fillWidth: true
        // Whether @p child is a footer with something in it. Untyped, because a check against a type declared in QML
        // fails for an object of an engine other than the newest (module_types.hpp); only a footer declares
        // `holding`. Declared here, not on the overlay, so it is not part of the restyle API.
        function holdsFooter(child: var): bool {
            return child?.holding === true
        }
        // The footer reads the note from the area it sits in.
        property string footerNote: contentColumn.owner.footerNote
        // A sheet's footer fills the sheet's width, so its action is as wide as a thumb needs; the footer reads this
        // from the area it sits in.
        property bool stretchesFooter: contentColumn.sheet
        visible: {
            for (let i = 0; i < footerArea.children.length; ++i) {
                if (footerArea.holdsFooter(footerArea.children[i]))
                    return true
            }
            return false
        }
    }
}
