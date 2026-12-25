// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts

// A tree of rows: the children are the rows' content, one after the other, each pushed in by its depth (the child's
// `treeDepth`); each row has a disclosure mark and a selection and focus background behind its content. The tree is
// one tab stop; C++ owns the focused row and what a key does (`ui::treeStep`), QML only names the key and the press.
MorphWidget {
    id: root

    // One record per child, in order: `{depth, hasChildren, expanded}`.
    property var rows: []
    // The selected and the focused row, as indexes into `rows`; -1 for none.
    property int selectedIndex: -1
    property int focusedIndex: -1
    property string label: ""
    // Counts the changes of the children's places, which the row marks read to find their child again.
    property real revision: 0
    readonly property Item content: column

    implicitWidth: column.implicitWidth
    implicitHeight: column.implicitHeight
    activeFocusOnTab: true
    focusTarget: root
    defaultRole: Accessible.Tree
    defaultName: root.label
    // The focus stays on the tree as the arrow keys move from row to row, so the tree says which row they are on.
    Accessible.description: [root.focusedIndex >= 0 && root.focusedIndex < root.rows.length
                             ? root.rowText(root.focusedIndex) + ", " + root.placeText(root.focusedIndex) : "",
                             root.accessibleDescription].filter(line => line !== "").join("\n")

    // What `item` says: its accessible name, else its text, else what the items in it say. Untyped, because a row's
    // content is any item.
    function textOf(item: var): string {
        if (!item || !item.visible)
            return ""
        for (const own of [item["accessibleName"], item["text"]]) {
            if (typeof own === "string" && own !== "")
                return own
        }
        const said = []
        for (const child of item.children) {
            const text = root.textOf(child)
            if (text !== "")
                said.push(text)
        }
        return said.join(" ")
    }
    function rowText(index: int): string {
        return root.revision >= 0 && index < column.children.length ? root.textOf(column.children[index]) : ""
    }
    // The level and the place among the rows.
    function placeText(index: int): string {
        return qsTr("level %1, %2 of %3").arg(root.rows[index].depth + 1).arg(index + 1).arg(root.rows.length)
    }

    // A scroll around the tree follows the focused item, which is the tree whatever row has the focus, so the focused
    // row is revealed here. Once the turn is over: the scroll has then followed the tree, and new rows have a place.
    onFocusedIndexChanged: Qt.callLater(root.revealFocusedRow)
    onActiveFocusChanged: Qt.callLater(root.revealFocusedRow)
    function revealFocusedRow() {
        const row = root.focusedIndex >= 0 ? column.children[root.focusedIndex] ?? null : null
        if (!root.activeFocus || !row)
            return
        for (let up = root.parent; up; up = up.parent)
            root.revealIn(up, row)
    }

    // Asks `ancestor` to scroll `row` into view when it scrolls. The parameter is untyped because an ancestor is any
    // item, and only some of them have `revealRect`.
    function revealIn(ancestor: var, row: Item) {
        if (typeof ancestor.revealRect === "function")
            ancestor.revealRect(root, 0, row.y, root.width, row.height)
    }

    ColumnLayout {
        id: column
        anchors.fill: parent
        spacing: 0
    }

    // What sits behind a row's content and in front of its indent: the selection, the focus ring and the disclosure
    // mark. Below the content in stacking order, so a press the content takes never reaches the row.
    Repeater {
        model: root.rows
        delegate: Item {
            id: chrome
            required property int index
            required property var modelData
            readonly property Item rowItem: root.revision >= 0 && chrome.index < column.children.length
                                            ? column.children[chrome.index] : null
            z: -0.5
            x: 0
            y: chrome.rowItem ? chrome.rowItem.y : 0
            width: root.width
            height: chrome.rowItem ? chrome.rowItem.height : 0
            visible: chrome.rowItem !== null
            Accessible.role: Accessible.TreeItem
            Accessible.name: root.rowText(chrome.index)
            Accessible.selected: chrome.index === root.selectedIndex
            Accessible.focused: root.activeFocus && chrome.index === root.focusedIndex
            // The level and the place among the rows, read to assistive technology as the description: Qt Quick has
            // no tree item level or set position of its own.
            Accessible.description: root.placeText(chrome.index)
            // Qt 6.8's Accessible has no `expandable` or `expanded`, so they are set where they exist rather than
            // declared, which would stop the tree loading there.
            Component.onCompleted: {
                const a11y = chrome.Accessible
                if ("expanded" in a11y) {
                    a11y["expandable"] = Qt.binding(() => chrome.modelData.hasChildren)
                    a11y["expanded"] = Qt.binding(() => chrome.modelData.expanded)
                }
            }

            Rectangle {
                objectName: "rowBackground"
                anchors.fill: parent
                color: chrome.index === root.selectedIndex ? Qt.alpha(root.scheme.info, 0.15) : "transparent"
                border.width: root.activeFocus && chrome.index === root.focusedIndex ? 2 : 0
                border.color: root.scheme.info
            }

            MouseArea {
                anchors.fill: parent
                onPressed: {
                    root.forceActiveFocus()
                    root.fire("press", [chrome.index, false])
                }
            }

            Text {
                objectName: "disclosure"
                x: chrome.modelData.depth * Theme.spaceOf(3)
                width: Theme.unitWidth * 2
                height: parent.height
                verticalAlignment: Text.AlignVCenter
                horizontalAlignment: Text.AlignHCenter
                color: root.scheme.muted
                font: Theme.bodyFont
                text: chrome.modelData.hasChildren ? (chrome.modelData.expanded ? "▾" : "▸") : ""
                MouseArea {
                    anchors.fill: parent
                    enabled: chrome.modelData.hasChildren
                    onPressed: {
                        root.forceActiveFocus()
                        root.fire("press", [chrome.index, true])
                    }
                }
            }
        }
    }

    // The tree's own keys, after its chords (the base's handler runs both): plain keys, or exactly Ctrl with an arrow
    // for a move, so an ancestor's chord with other modifiers still reaches it.
    function ownKey(event: var): bool {
        const mods = event.modifiers & ~Qt.KeypadModifier
        const plain = mods === Qt.NoModifier
        const ctrl = mods === Qt.ControlModifier
        let name = ""
        switch (event.key) {
        case Qt.Key_Up:
            name = ctrl ? "moveUp" : plain ? "up" : ""
            break
        case Qt.Key_Down:
            name = ctrl ? "moveDown" : plain ? "down" : ""
            break
        case Qt.Key_Left:
            name = ctrl ? "moveOut" : plain ? "left" : ""
            break
        case Qt.Key_Right:
            name = ctrl ? "moveIn" : plain ? "right" : ""
            break
        case Qt.Key_Home:
            name = plain ? "home" : ""
            break
        case Qt.Key_End:
            name = plain ? "end" : ""
            break
        case Qt.Key_Asterisk:
            // Shift is how most layouts type the asterisk.
            name = plain || mods === Qt.ShiftModifier ? "openSiblings" : ""
            break
        case Qt.Key_Return:
        case Qt.Key_Enter:
            name = plain ? "enter" : ""
            break
        }
        if (name === "")
            return false
        root.fire("key", name)
        return true
    }
}
