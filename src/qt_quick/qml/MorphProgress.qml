// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls

// A progress bar with a label; a negative value is indeterminate. The fill is the scheme's accent on its track,
// drawn here rather than by the style, which paints its own colours.
MorphWidget {
    id: root

    property real value: -1
    property string label: ""

    defaultName: root.label
    defaultRole: Accessible.ProgressBar
    accessibleItem: bar
    implicitWidth: Math.max(bar.implicitWidth, caption.implicitWidth)
    implicitHeight: bar.implicitHeight + (caption.visible ? caption.implicitHeight : 0)

    Column {
        anchors.fill: parent

        ProgressBar {
            id: bar
            width: parent.width
            indeterminate: root.value < 0
            Accessible.role: root.accessibleRole
            Accessible.name: root.accessibleName
            value: root.value < 0 ? 0 : root.value

            background: Rectangle {
                objectName: "track"
                implicitWidth: 20 * Theme.unitWidth
                implicitHeight: Theme.spaceOf(1)
                radius: height / 2
                color: root.scheme.track
            }

            contentItem: Item {
                implicitWidth: 20 * Theme.unitWidth
                implicitHeight: Theme.spaceOf(1)
                clip: true

                // Determinate: as wide as the value's share of the track. Indeterminate: a third of the track that
                // slides across it on a loop, which replaces the style's own animation this item takes the place of.
                Rectangle {
                    id: fill
                    objectName: "fill"
                    height: parent.height
                    width: bar.indeterminate ? parent.width / 3 : bar.visualPosition * parent.width
                    radius: height / 2
                    color: root.scheme.accent
                    // How far across the segment is, from wholly before the track to wholly past it: a running
                    // animation keeps the ends it started with, so it runs a share and the width is read as it is.
                    property real phase: 0
                    x: bar.indeterminate ? fill.phase * (bar.availableWidth + fill.width) - fill.width : 0

                    NumberAnimation on phase {
                        running: bar.indeterminate && root.visible
                        loops: Animation.Infinite
                        from: 0
                        to: 1
                        duration: 1200
                    }
                }
            }
        }

        Label {
            textFormat: Text.PlainText
            font: Theme.bodyFont
            id: caption
            visible: root.label !== ""
            text: root.label
            width: parent.width
            wrapMode: Text.Wrap
            color: root.scheme.text
            // The bar is named by it.
            Accessible.ignored: true
        }
    }
}
