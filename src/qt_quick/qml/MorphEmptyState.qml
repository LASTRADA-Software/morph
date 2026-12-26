// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// What a region shows when it has nothing to show: an icon, a title, a text and an optional action.
MorphWidget {
    id: root

    property string title: ""
    property string text: ""
    property string icon: ""
    property string actionLabel: ""

    // The icon's URL in the theme's set: the node's own, else the set's `empty`.
    readonly property string iconSource: Theme.iconSource(root.icon !== "" ? root.icon : "empty")

    implicitWidth: column.implicitWidth
    implicitHeight: column.implicitHeight

    ColumnLayout {
        id: column
        anchors.fill: parent

        Image {
            objectName: "icon"
            Layout.alignment: Qt.AlignHCenter
            visible: root.iconSource !== ""
            source: root.iconSource
            sourceSize.height: Theme.unitHeight * 2
            Layout.preferredHeight: Theme.unitHeight * 2
            Layout.preferredWidth: Theme.unitHeight * 2
        }

        Label {
            textFormat: Text.PlainText
            Layout.alignment: Qt.AlignHCenter
            visible: root.icon !== "" && root.iconSource === ""
            text: root.icon
            color: root.scheme.muted
            font.pixelSize: Theme.unitHeight * 2
        }

        Label {
            textFormat: Text.PlainText
            font: Theme.strongFont
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignHCenter
            text: root.title
            color: root.scheme.text
            wrapMode: Text.Wrap
        }

        Label {
            textFormat: Text.PlainText
            font: Theme.bodyFont
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignHCenter
            visible: root.text !== ""
            text: root.text
            color: root.scheme.muted
            wrapMode: Text.Wrap
        }

        MorphSmallButton {
            objectName: "action"
            owner: root
            scheme: root.scheme
            ghost: false
            leftPadding: Theme.spaceOf(3)
            rightPadding: Theme.spaceOf(3)
            Layout.alignment: Qt.AlignHCenter
            visible: root.actionLabel !== ""
            text: root.actionLabel
            onClicked: root.fire("action", undefined)
        }
    }
}
