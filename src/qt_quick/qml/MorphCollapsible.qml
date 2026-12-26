// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A section with a title, a header beside it that stays usable while closed, and content shown only while open.
// Its control asks to open or close it, and reports the state asked for.
MorphWidget {
    id: root

    property string title: ""
    property bool open: true
    readonly property Item content: body
    readonly property Item headerArea: header.slot

    // Whether a shown body child stretches down; the body then takes the spare height, else a filler does, which keeps
    // the body under the header instead of centred in the spare height.
    readonly property bool bodyStretches: {
        for (const child of body.children) {
            if (child.visible && child.heightKind === 2)
                return true
        }
        return false
    }

    focusTarget: header.toggle
    implicitWidth: column.implicitWidth
    implicitHeight: column.implicitHeight
    // What an open body cannot be narrower than, so a page around it scrolls sideways to all of it.
    needWidth: root.open ? body.Layout.minimumWidth : -1
    haveWidth: body.width
    contentMinimumWidth: root.needWidth
    overflowKind: "collapsible"

    // The header and the body sit with no spacing between them: a closed section is as tall as its header, and an open
    // one is its header with its body directly under it.
    ColumnLayout {
        id: column
        anchors.fill: parent
        spacing: 0

        MorphSectionHeader {
            id: header
            owner: root
            Layout.fillWidth: true
            title: root.title
            open: root.open
            scheme: root.scheme
            onToggled: {
                root.open = !root.open
                root.fire("toggle", root.open)
            }
        }

        MorphShareColumn {
            id: body
            Layout.fillWidth: true
            Layout.fillHeight: root.bodyStretches
            visible: root.open
        }

        Item {
            Layout.fillHeight: true
            visible: !root.bodyStretches
        }
    }
}
