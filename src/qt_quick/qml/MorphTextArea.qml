// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls

// A multi-line text input. Every user edit reports the whole text; focus leaving after an edit commits. Enter
// inserts a line break.
MorphField {
    id: root

    property string placeholder: ""
    // Whether the text and the placeholder are drawn in the mono face; set once.
    property bool mono: false
    // Whether a line longer than the field wraps; without it the area scrolls sideways. Set once.
    property bool wrap: true
    property bool edited: false
    // Reports what was typed as committed, once: the focus leaves, or a chord an ancestor declares is about to run.
    function commitEdit() {
        if (!root.edited || root.givenUp)
            return
        root.edited = false
        root.fire("commit", area.text)
    }
    // Set while C++ writes the text, so the write is not taken for an edit.
    property bool assigning: false

    function assign(value: string) {
        if (area.text === value)
            return
        root.assigning = true
        area.text = value
        root.assigning = false
    }

    // Scrolls every scrolling ancestor so that the line the cursor is on is in view.
    function revealCursor() {
        const cursor = area.cursorRectangle
        for (let up = root.parent; up; up = up.parent)
            root.revealIn(up, cursor)
    }

    // Asks `ancestor` to scroll the cursor's rectangle into view when it scrolls. The parameter is untyped because an
    // ancestor is any item, and only some of them have `revealRect`.
    function revealIn(ancestor: var, cursor: rect) {
        if (typeof ancestor.revealRect === "function")
            ancestor.revealRect(area, cursor.x, cursor.y, cursor.width, cursor.height)
    }

    control: area
    frame: view
    accessibleItem: area
    defaultRole: Accessible.EditableText

    // The box the text scrolls in: as tall as the text, unless the widget was given a height, less the caption and the
    // messages. It scrolls itself only while the text does not fit.
    Flickable {
        id: view
        objectName: "textView"
        width: root.controlWidth
        height: root.heightKind !== 0 ? Math.max(Theme.targetHeight, implicitHeight + root.height - root.implicitHeight)
                                      : implicitHeight
        implicitWidth: area.implicitWidth
        implicitHeight: area.implicitHeight
        boundsBehavior: Flickable.StopAtBounds
        interactive: contentHeight > height || contentWidth > width
        clip: true
        ScrollBar.vertical: MorphScrollBar {
            scheme: root.scheme
            policy: view.contentHeight > view.height ? ScrollBar.AsNeeded : ScrollBar.AlwaysOff
        }
        ScrollBar.horizontal: MorphScrollBar {
            scheme: root.scheme
            policy: view.contentWidth > view.width ? ScrollBar.AsNeeded : ScrollBar.AlwaysOff
        }

        TextArea.flickable: TextArea {
            font: root.mono ? Theme.monoFontOf(Theme.monoPixels, Font.Normal)
                                      : Theme.controlFontOf(Font.Normal)
            id: area
            // The widget's own chords come before the control's handling of the key. Tab and Backtab move the focus, as
            // in every other field, unless a chord takes them: the area never writes a tab into its value.
            Keys.priority: Keys.BeforeItem
            Keys.onPressed: event => {
                if (event.key !== Qt.Key_Tab && event.key !== Qt.Key_Backtab) {
                    event.accepted = root.takeOwnChord(event) || root.takeReservedChord(event)
                    return
                }
                event.accepted = true
                if (root.takeOwnChord(event) || root.takeAncestorChord(event))
                    return
                const forward = event.key === Qt.Key_Tab && (event.modifiers & Qt.ShiftModifier) === 0
                const next = area.nextItemInFocusChain(forward)
                if (next && next !== area)
                    next.forceActiveFocus(forward ? Qt.TabFocusReason : Qt.BacktabFocusReason)
            }
            color: root.scheme.text
            placeholderTextColor: root.scheme.placeholderText
            // Each side set itself: the style's own left padding is wider than its others.
            leftPadding: Theme.inputPaddingX
            rightPadding: Theme.inputPaddingX
            // The first line sits where a single-line input's text sits.
            topPadding: Math.max(0, (Theme.targetHeight - lineMetrics.height) / 2)
            bottomPadding: topPadding
            // The area's natural width is its insets alone: the style's own also counts the wrapped text, which is as wide as
            // the area itself, so an area in a content-sized container would size from its own width.
            implicitWidth: Math.max(implicitBackgroundWidth + leftInset + rightInset, leftPadding + rightPadding)
            FontMetrics {
                id: lineMetrics
                font: area.font
            }
            background: MorphInputBackground {
                tone: root.shownTone
                scheme: root.scheme
                focused: area.activeFocus
                readOnly: root.readOnly
                implicitHeight: Theme.targetHeight * 2
            }
            readOnly: root.readOnly
            placeholderText: root.placeholder
            Component.onCompleted: root.plainPlaceholder(area)
            wrapMode: root.wrap ? TextEdit.Wrap : TextEdit.NoWrap
            // Declared, as the text input's field declares them.
            Accessible.role: root.accessibleRole
            Accessible.name: root.accessibleName
            Accessible.description: root.accessibleDescription
            onTextChanged: {
                if (root.assigning || root.readOnly)
                    return
                root.edited = true
                root.givenUp = false
                root.fire("change", text)
            }
            onActiveFocusChanged: {
                if (!activeFocus)
                    root.commitEdit()
            }
        }
    }
}
