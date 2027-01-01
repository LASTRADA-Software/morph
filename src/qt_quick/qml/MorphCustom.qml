// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts

// The box of a custom component that is a plain item: it has the sizing a container reads, which the component does not
// declare. The component fills it on an axis the sizing gives room on, and on the other keeps the size it has in a
// layout of its own, its `Layout` properties included.
MorphWidget {
    id: root

    // The component's item, which C++ gives at creation.
    property Item component: null

    implicitWidth: holder.implicitWidth
    implicitHeight: holder.implicitHeight
    focusTarget: root.component ?? root

    function fill() {
        if (!root.component)
            return
        if (root.widthKind !== 0) {
            root.component.Layout.fillWidth = true
            root.component.Layout.maximumWidth = Number.POSITIVE_INFINITY
        }
        if (root.heightKind !== 0) {
            root.component.Layout.fillHeight = true
            root.component.Layout.maximumHeight = Number.POSITIVE_INFINITY
        }
    }
    onWidthKindChanged: root.fill()
    onHeightKindChanged: root.fill()
    Component.onCompleted: {
        if (root.component)
            root.component.parent = holder
        root.fill()
    }

    GridLayout {
        id: holder
        anchors.fill: parent
        columns: 1
    }
}
