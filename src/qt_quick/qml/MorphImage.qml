// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls

// A picture the interpreter fetched, with clickable regions over it. While it loads and after a failure the node
// shows its text alternative, muted. A press reports its position in image pixels and C++ decides whether it hit a
// region; a region also takes focus, in list order, and Enter or Space reports it.
MorphWidget {
    id: root

    // `loading`, `ready` or `failed`.
    property string phase: "loading"
    // Why the picture is not shown, while `failed`.
    property string failure: ""
    // The picture's bytes as a `data:` URL while `ready`; Qt Quick decodes it off the main thread.
    property url sourceUrl: ""
    // The text alternative; empty marks the picture decorative, hidden from assistive technology.
    property string alt: ""
    // 0 contain, 1 cover, 2 width, 3 none.
    property int fit: 0
    // Multiplies the size `width` or `none` gives.
    property real zoom: 1
    // Each `{id, x, y, width, height, label}`, in image pixels.
    property var regions: []
    // The id of the region drawn highlighted, or empty.
    property string selectedRegion: ""

    readonly property bool shown: phase === "ready" && picture.status === Image.Ready
    readonly property real naturalWidth: picture.implicitWidth
    readonly property real naturalHeight: picture.implicitHeight
    readonly property real ratio: naturalWidth > 0 ? naturalHeight / naturalWidth : 0
    // The width a `width` fit fills: its container's. Nothing this item sizes feeds it, so a container that sizes itself
    // by its content cannot loop through it; one that does must give the width.
    readonly property real availableWidth: root.parent ? root.parent.width : 0
    // The size the picture is drawn at, and the item's own: `none` is the picture's size times the zoom, `width` the
    // available width times the zoom, and `contain` and `cover` the width the container gives. The item is exactly
    // that size, so a container that scrolls sees all of it, and the press area and the regions are over the picture.
    readonly property real drawnWidth: fit === 3 ? naturalWidth * zoom
                                                 : fit === 2 ? (availableWidth > 0 ? availableWidth : naturalWidth) * zoom
                                                             : width
    readonly property real drawnHeight: fit === 0 || fit === 1 ? height : drawnWidth * ratio
    // Image pixels to device-independent pixels, and where the drawn picture starts inside the item.
    readonly property real factor: naturalWidth > 0 ? picture.paintedWidth / naturalWidth : 1
    readonly property real offsetX: (picture.width - picture.paintedWidth) / 2
    readonly property real offsetY: (picture.height - picture.paintedHeight) / 2

    // Reports a press at a point of the item, in image pixels, as the pointer would.
    function press(px: real, py: real): void {
        if (!root.shown)
            return
        root.fire("press", [(px - root.offsetX) / root.factor, (py - root.offsetY) / root.factor])
    }

    // Reports a region as Enter or Space on it would.
    function activate(regionId: string): void {
        root.fire("region", regionId)
    }

    defaultName: alt
    defaultRole: Accessible.Graphic
    Accessible.ignored: alt === ""
    // A width or natural-size picture is as wide as it is drawn, whatever its container's width; the others take the
    // container's.
    fillsAcross: fit === 0 || fit === 1
    // A cover fit cuts what does not fit, so nothing outside the item shows.
    clip: fit === 1
    implicitWidth: shown ? (fit === 2 || fit === 3 ? drawnWidth : naturalWidth) : altLabel.implicitWidth
    implicitHeight: shown ? (fit === 2 || fit === 3 ? drawnWidth * ratio
                                                    : (width > 0 ? width : naturalWidth) * ratio)
                         : altLabel.implicitHeight

    Image {
        id: picture
        objectName: "picture"
        width: root.drawnWidth
        height: root.drawnHeight
        visible: root.shown
        source: root.phase === "ready" ? root.sourceUrl : ""
        asynchronous: true
        cache: false
        fillMode: root.fit === 1 ? Image.PreserveAspectCrop : Image.PreserveAspectFit
    }

    Label {
        textFormat: Text.PlainText
        font: Theme.bodyFont
        id: altLabel
        objectName: "alt"
        visible: !root.shown
        width: root.width
        text: root.phase === "failed" && root.failure !== "" ? root.alt + " (" + root.failure + ")" : root.alt
        color: root.scheme.muted
        wrapMode: Text.Wrap
    }

    MouseArea {
        anchors.fill: parent
        enabled: root.shown
        onClicked: mouse => root.press(mouse.x, mouse.y)
    }

    Repeater {
        model: root.shown ? root.regions : []

        Rectangle {
            id: region
            required property var modelData
            required property int index
            objectName: "region"
            x: root.offsetX + modelData.x * root.factor
            y: root.offsetY + modelData.y * root.factor
            width: modelData.width * root.factor
            height: modelData.height * root.factor
            color: "transparent"
            // A region the item cuts off is neither drawn nor focusable.
            visible: x + width > 0 && x < root.width && y + height > 0 && y < root.height
            border.width: modelData.id === root.selectedRegion || activeFocus ? 2 : 0
            border.color: root.scheme.focus
            activeFocusOnTab: true
            Accessible.role: Accessible.Button
            Accessible.name: modelData.label !== "" ? modelData.label : modelData.id
            Accessible.onPressAction: root.activate(modelData.id)
            Keys.onReturnPressed: root.activate(modelData.id)
            Keys.onEnterPressed: root.activate(modelData.id)
            Keys.onSpacePressed: root.activate(modelData.id)
        }
    }
}
