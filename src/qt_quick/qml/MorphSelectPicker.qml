// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls

// The drop-down of a select that is searched, chooses several options, or whose options have groups or details: a closed
// field that opens a list with an optional search line above it. What it lists, filters and highlights is decided in
// C++: it draws the rows it is given and reports what the user does.
Control {
    id: root

    // The select it belongs to, a MorphField: its chords, colours, name and state. Untyped, because a property typed
    // with a type declared in QML refuses an object of an engine other than the newest (module_types.hpp).
    required property var field
    // What the closed field shows.
    property string shown: ""
    // The list's rows: `{heading, label, labelRuns, detail, detailRuns, count, spoken}`, the runs empty for a text
    // without a match.
    property var rows: []
    // For each row the place of its option among the chosen ones, from 1; 0 for one that is not chosen.
    property var places: []
    // The highlighted row, or -1, and how many of the rows are options.
    property int highlightedRow: -1
    property int listed: 0
    property bool searched: false
    property bool multiple: false
    readonly property bool listOpen: dropdown.visible
    readonly property int maxRows: 8
    readonly property real rowHeight: Theme.targetHeight - 2

    // The list is about to open: its rows start from an empty search.
    signal opening
    signal opened
    signal searchEdited(text: string)
    // A move of the highlight, as the `SelectMove` index, in a list that shows `shown` rows.
    signal moved(move: int, shown: int)
    // A letter typed in a list without a search line.
    signal jumped(text: string)
    signal picked(row: int)

    function openList() {
        if (root.field.readOnly || dropdown.visible)
            return
        root.opening()
        searchLine.text = ""
        dropdown.open()
    }
    function closeList() {
        dropdown.close()
    }
    // Says `text` to assistive technology, where Qt can.
    function announce(text: string) {
        const accessible = /** @type {any} */ (root.Accessible)
        if (text !== "" && typeof accessible.announce === "function")
            accessible.announce(text)
    }
    function spokenRow(): string {
        return root.rows[root.highlightedRow]?.spoken ?? ""
    }
    function announceMatches() {
        if (dropdown.visible && searchLine.text !== "")
            root.announce([root.listed === 1 ? "1 match" : root.listed + " matches", root.spokenRow()]
                          .filter(part => part !== "").join(", "))
    }
    function moveBy(move: int) {
        root.moved(move, Math.max(1, Math.floor(list.height / root.rowHeight)))
        list.positionViewAtIndex(root.highlightedRow, ListView.Contain)
        root.announce(root.spokenRow())
    }
    // The keys of the open list, wherever in it the focus is.
    function listKey(event: var): bool {
        const plain = root.field.plainKey(event)
        switch (event.key) {
        case Qt.Key_Up:
        case Qt.Key_Down:
        case Qt.Key_PageUp:
        case Qt.Key_PageDown:
            if (plain)
                root.moveBy([Qt.Key_Up, Qt.Key_Down, Qt.Key_PageUp, Qt.Key_PageDown].indexOf(event.key))
            return true
        case Qt.Key_Home:
        case Qt.Key_End:
            // In a search line they move its cursor.
            if (root.searched)
                return false
            if (plain)
                root.moveBy(event.key === Qt.Key_Home ? 4 : 5)
            return true
        case Qt.Key_Return:
        case Qt.Key_Enter:
            if (plain && root.highlightedRow >= 0)
                root.picked(root.highlightedRow)
            return true
        case Qt.Key_Tab:
        case Qt.Key_Backtab: {
            // The focus goes on from the field, as it does from any other.
            root.closeList()
            const next = root.nextItemInFocusChain(event.key === Qt.Key_Tab)
            if (next)
                next.forceActiveFocus(event.key === Qt.Key_Tab ? Qt.TabFocusReason : Qt.BacktabFocusReason)
            return true
        }
        }
        if (root.searched)
            return false
        if (plain && event.key === Qt.Key_Space) {
            if (root.highlightedRow >= 0)
                root.picked(root.highlightedRow)
            return true
        }
        if (event.key !== Qt.Key_Escape && event.text > " " && event.text !== "\u007f") {
            root.jumped(event.text)
            list.positionViewAtIndex(root.highlightedRow, ListView.Contain)
            root.announce(root.spokenRow())
            return true
        }
        return false
    }

    onRowsChanged: Qt.callLater(root.announceMatches)
    onEnabledChanged: {
        if (!enabled)
            root.closeList()
    }

    font: Theme.controlFontOf(Font.Normal)
    padding: 0
    focusPolicy: Qt.StrongFocus
    hoverEnabled: true
    Accessible.role: root.field.accessibleRole
    Accessible.name: root.field.accessibleName
    // The focus stays on the field, so the field says what is chosen.
    Accessible.description: [root.field.defaultName === root.shown && root.field.accessibleName === root.shown
                             ? "" : root.shown, root.field.accessibleDescription].filter(line => line !== "").join("\n")
    Accessible.onPressAction: root.openList()
    Keys.onPressed: event => {
        if (root.field.takeControlChord(event)) {
            event.accepted = true
            return
        }
        const enter = event.key === Qt.Key_Return || event.key === Qt.Key_Enter
        const down = event.key === Qt.Key_Down && (root.field.plainKey(event) || event.modifiers === Qt.AltModifier)
        event.accepted = down || (root.field.plainKey(event) && (enter || event.key === Qt.Key_Space))
        if (event.accepted && !(enter && root.field.takeAncestorChord(event)))
            root.openList()
    }

    background: MorphInputBackground {
        tone: root.field.shownTone
        scheme: root.field.scheme
        focused: root.visualFocus || dropdown.visible
        readOnly: root.field.readOnly
    }
    // The value starts `input.paddingX` in from the border, and stops short of the chevron.
    contentItem: Text {
        objectName: "value"
        leftPadding: Theme.inputPaddingX
        rightPadding: indicator.width + Theme.inputPaddingX * 2
        text: root.shown
        textFormat: Text.PlainText
        font: root.font
        color: root.field.scheme.text
        elide: Text.ElideRight
        verticalAlignment: Text.AlignVCenter
    }

    Image {
        id: indicator
        objectName: "indicator"
        x: root.width - width - Theme.inputPaddingX
        y: (root.height - height) / 2
        // The names a plain drop-down's indicator looks for.
        readonly property string ownSource: Theme.iconSource(dropdown.visible ? "select.close" : "select.open")
        readonly property string themedSource: ownSource !== ""
                ? ownSource : Theme.iconSource(dropdown.visible ? "nav.collapse" : "nav.expand")
        source: themedSource

        Text {
            textFormat: Text.PlainText
            anchors.centerIn: parent
            visible: parent.themedSource === ""
            text: dropdown.visible ? "▴" : "▾"
            color: root.field.scheme.muted
        }
    }

    TapHandler {
        onTapped: {
            root.forceActiveFocus(Qt.MouseFocusReason)
            if (dropdown.visible)
                root.closeList()
            else
                root.openList()
        }
    }

    Popup {
        id: dropdown
        objectName: "selectList"
        y: root.height
        // Wide enough for a label beside its detail, however narrow the field.
        width: Math.max(root.width, Theme.unitWidth * 20)
        padding: Theme.spaceOf(1)
        focus: true
        // A press on the field closes the list by the field's own tap.
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent
        onAboutToShow: {
            placement.place(dropdown, root)
            list.positionViewAtIndex(root.highlightedRow, ListView.Contain)
        }
        onWidthChanged: {
            if (visible)
                placement.place(dropdown, root)
        }
        onOpened: {
            if (root.searched)
                searchLine.forceActiveFocus(Qt.PopupFocusReason)
            else
                list.forceActiveFocus(Qt.PopupFocusReason)
            root.opened()
        }
        // The focus returns to the field, wherever the list closes from.
        onClosed: {
            if (root.visible && root.enabled)
                root.forceActiveFocus(Qt.PopupFocusReason)
        }

        MorphPopupPlacement {
            id: placement
        }

        background: MorphPopupBackground {
        }

        contentItem: Column {
            spacing: Theme.spaceOf(1)

            TextField {
                id: searchLine
                objectName: "search"
                visible: root.searched
                width: parent.width
                font: root.font
                leftPadding: Theme.inputPaddingX
                rightPadding: Theme.inputPaddingX
                color: Theme.cardScheme.text
                background: MorphInputBackground {
                    scheme: Theme.cardScheme
                    focused: searchLine.activeFocus
                }
                Accessible.role: Accessible.EditableText
                Accessible.name: root.field.accessibleName
                Accessible.searchEdit: true
                Keys.priority: Keys.BeforeItem
                Keys.onPressed: event => event.accepted = root.listKey(event)
                onTextEdited: root.searchEdited(text)
            }

            Label {
                objectName: "noRows"
                visible: root.listed === 0
                width: parent.width
                height: root.rowHeight
                leftPadding: Theme.spaceOf(2)
                text: searchLine.text === "" ? "No entries" : "No matches"
                textFormat: Text.PlainText
                font: root.font
                color: Theme.cardScheme.muted
                verticalAlignment: Text.AlignVCenter
            }

            ListView {
                id: list
                objectName: "options"
                width: parent.width
                height: Math.min(count, root.maxRows) * root.rowHeight
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                model: root.rows
                currentIndex: root.highlightedRow
                highlightFollowsCurrentItem: false
                Accessible.role: Accessible.List
                Accessible.name: root.field.accessibleName
                Keys.onPressed: event => event.accepted = root.listKey(event)
                ScrollBar.vertical: MorphScrollBar {
                    scheme: Theme.cardScheme
                }

                delegate: Item {
                    id: row
                    objectName: modelData.heading ? "heading" : "option"
                    required property int index
                    required property var modelData
                    readonly property bool highlighted: index === root.highlightedRow
                    readonly property int place: root.places[index] ?? 0
                    width: ListView.view ? ListView.view.width : implicitWidth
                    height: root.rowHeight
                    Accessible.role: modelData.heading ? Accessible.StaticText : Accessible.ListItem
                    Accessible.name: modelData.spoken
                    Accessible.selectable: !modelData.heading
                    Accessible.selected: place > 0
                    Accessible.onPressAction: {
                        if (!row.modelData.heading)
                            root.picked(row.index)
                    }

                    Rectangle {
                        objectName: "optionFill"
                        anchors.fill: parent
                        radius: Theme.radiusBadge
                        color: !row.modelData.heading && (row.highlighted || hover.hovered) ? Theme.cardScheme.hover
                                                                                            : "transparent"
                    }
                    HoverHandler {
                        id: hover
                    }
                    TapHandler {
                        onTapped: {
                            if (!row.modelData.heading)
                                root.picked(row.index)
                        }
                    }

                    // What the search matches is drawn in the theme's strong weight, as rich text then, which is cut
                    // at the edge; a text without a match ends in an ellipsis.
                    component Matched: Text {
                        property var runs: []
                        property string plain: ""
                        text: runs.length > 0 ? root.field.runsHtml(runs) : plain
                        textFormat: runs.length > 0 ? Text.RichText : Text.PlainText
                        elide: runs.length > 0 ? Text.ElideNone : Text.ElideRight
                        clip: runs.length > 0
                        verticalAlignment: Text.AlignVCenter
                        height: row.height
                        Accessible.ignored: true
                    }

                    Matched {
                        id: label
                        objectName: "label"
                        x: Theme.spaceOf(2)
                        width: Math.min(implicitWidth, row.width - x - Theme.spaceOf(2) - mark.room)
                        runs: row.modelData.labelRuns
                        plain: row.modelData.heading ? row.modelData.label + " (" + row.modelData.count + ")"
                                                     : row.modelData.label
                        font.family: root.font.family
                        font.pixelSize: root.font.pixelSize
                        font.weight: Theme.textWeightOf(row.modelData.heading || (row.place > 0 && !root.searched)
                                                        ? Theme.strongWeight : Font.Normal)
                        color: row.modelData.heading ? Theme.cardScheme.muted : Theme.cardScheme.text
                    }
                    // Muted, at the end of the row, in what the label leaves it.
                    Matched {
                        objectName: "detail"
                        readonly property real room: row.width - label.x - label.width - Theme.spaceOf(4) - mark.room
                        visible: row.modelData.detail !== "" && room > 0
                        width: Math.max(0, Math.min(implicitWidth, room))
                        x: row.width - Theme.spaceOf(2) - mark.room - width
                        runs: row.modelData.detailRuns
                        plain: row.modelData.detail
                        font: root.font
                        color: Theme.cardScheme.muted
                    }
                    // A tick at the trailing edge, or with several to choose the option's place among the chosen ones.
                    Text {
                        id: mark
                        objectName: "check"
                        readonly property real room: visible ? implicitWidth + Theme.spaceOf(2) : 0
                        anchors.right: parent.right
                        anchors.rightMargin: Theme.spaceOf(2)
                        height: row.height
                        visible: row.place > 0
                        text: root.multiple ? "✓ " + row.place : "✓"
                        textFormat: Text.PlainText
                        font: root.font
                        color: Theme.cardScheme.accent
                        verticalAlignment: Text.AlignVCenter
                        Accessible.ignored: true
                    }
                }
            }
        }
    }
}
