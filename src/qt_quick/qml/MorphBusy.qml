// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls

// A busy indicator with a label, both shown while active; inactive, it draws nothing and takes no room.
MorphWidget {
    id: root

    property bool active: false
    property string label: ""

    defaultName: root.active ? root.label : ""
    defaultRole: Accessible.Animation
    accessibleItem: indicator
    implicitWidth: root.active ? indicator.width + row.spacing + labelItem.implicitWidth : 0
    implicitHeight: row.implicitHeight

    Row {
        id: row
        spacing: Theme.unitWidth

        BusyIndicator {
            id: indicator
            Accessible.role: root.accessibleRole
            Accessible.name: root.accessibleName
            running: root.active
            visible: root.active
            height: Theme.unitHeight * 1.5
            width: height
        }

        Label {
            textFormat: Text.PlainText
            font: Theme.bodyFont
            id: labelItem
            objectName: "label"
            width: Math.min(implicitWidth, Math.max(0, root.width - indicator.width - row.spacing))
            wrapMode: Text.Wrap
            color: root.scheme.text
            // The indicator is named by it.
            Accessible.ignored: true
            anchors.verticalCenter: parent.verticalCenter
            text: root.label
            visible: root.active
        }
    }
}
