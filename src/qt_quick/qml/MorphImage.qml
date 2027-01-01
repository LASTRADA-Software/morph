// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls

// A picture the interpreter fetched, with clickable regions over it. While it loads and after a failure the node
// shows its text alternative, muted. A press reports its position in image pixels and C++ decides whether it hit a
// region. The regions are one Tab stop, the picture itself: C++ owns which region is current and where a key goes
// (`ui::ImageRegionCursor`), and Enter or Space reports the current one.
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
    // Whether a press outside the regions does something; C++ writes it with the handler. The picture is then a control
    // itself: a Tab stop that Enter and Space press.
    property bool clickable: false
    // Whether a press on a region does something; C++ writes it with the handler.
    property bool regionsPressable: false
    // Whether C++ listens for the region the pointer or the keyboard comes to.
    property bool regionsWatched: false
    // The region the keyboard is on, or comes to with Tab, and the one under the pointer, as indexes into `regions`; -1
    // for none. C++ writes both.
    property int currentRegion: -1
    property int pointedRegion: -1
    // Whether the keyboard goes through the regions.
    readonly property bool walksRegions: (root.regionsPressable || root.regionsWatched) && root.currentRegion >= 0
    readonly property bool pressable: root.clickable && root.shown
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
    // What C++ places the regions and the pointer by: whether the picture is shown, the part of it the item shows and
    // where the pointer is, both in image pixels.
    readonly property var drawing: ({
        "shown": root.shown,
        "cut": [-root.offsetX / root.factor, -root.offsetY / root.factor, root.width / root.factor,
                root.height / root.factor],
        "point": regionHover.hovered ? [(regionHover.point.position.x - root.offsetX) / root.factor,
                                        (regionHover.point.position.y - root.offsetY) / root.factor] : []
    })
    // Once the bindings it reads have settled: between a picture's size and its painted size the cut holds no region, and
    // the document would hear that the region went and came.
    onDrawingChanged: Qt.callLater(root.reportDrawing)
    function reportDrawing() {
        root.fire("drawing", root.drawing)
    }

    // Reports a press at a point of the item, in image pixels, as the pointer would.
    function press(px: real, py: real): void {
        if (!root.shown)
            return
        root.fire("press", [(px - root.offsetX) / root.factor, (py - root.offsetY) / root.factor])
    }

    // Presses the picture itself, as Enter, Space or assistive technology does.
    function pressPicture() {
        if (root.pressable)
            root.fire("click", undefined)
    }
    function ownKey(event: var): bool {
        if (!root.activeFocus || !root.plainKey(event))
            return false
        const enter = event.key === Qt.Key_Return || event.key === Qt.Key_Enter || event.key === Qt.Key_Space
        if (!enter)
            return root.walksRegions && root.question("regionKey", event.key)
        if (root.walksRegions && root.regionsPressable)
            root.activate(root.currentRegion)
        else if (root.pressable)
            root.pressPicture()
        else
            return false
        return true
    }
    activeFocusOnTab: root.pressable || root.walksRegions
    Accessible.onPressAction: root.pressPicture()
    // The focus stays on the picture as the keys move from region to region, so the picture says which one they are on.
    Accessible.description: root.walksRegions ? root.regionName(root.currentRegion) : ""
    function regionName(index: int): string {
        const region = root.regions[index]
        return region ? (region.label !== "" ? region.label : region.id) : ""
    }

    onActiveFocusChanged: {
        root.fire("focused", root.activeFocus)
        Qt.callLater(root.revealRegion)
    }
    // A scroll around the picture follows the focused item, which is the whole picture, so the current region is
    // revealed here, once the scroll has followed the picture.
    onCurrentRegionChanged: Qt.callLater(root.revealRegion)
    function revealRegion() {
        const region = root.walksRegions ? root.regions[root.currentRegion] : undefined
        if (!root.activeFocus || !region)
            return
        for (let up = root.parent; up; up = up.parent)
            root.revealIn(up, region)
    }
    // Asks `ancestor` to scroll `region` into view when it scrolls. The parameter is untyped because an ancestor is any
    // item, and only some of them have `revealRect`.
    function revealIn(ancestor: var, region: var) {
        if (typeof ancestor.revealRect === "function")
            ancestor.revealRect(root, root.offsetX + region.x * root.factor, root.offsetY + region.y * root.factor,
                                region.width * root.factor, region.height * root.factor)
    }
    // The focus ring, over the picture; the current region has one of its own instead.
    Rectangle {
        objectName: "focusRing"
        z: 1
        anchors.fill: parent
        visible: root.pressable && !root.walksRegions && root.activeFocus
        color: "transparent"
        border.width: 2
        border.color: root.scheme.focus
    }

    // Reports the region at `index` as Enter or Space on it would.
    function activate(index: int): void {
        root.fire("region", index)
    }

    defaultName: alt
    defaultRole: root.shown && root.regions.length > 0 ? Accessible.Grouping
                                                       : root.pressable ? Accessible.Button : Accessible.Graphic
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
        // A picture whose header could be read and whose pixels cannot be decoded has failed.
        onStatusChanged: {
            if (picture.status === Image.Error && root.phase === "ready") {
                root.failure = "the picture could not be decoded"
                root.phase = "failed"
            }
        }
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
        // A picture nothing listens to leaves the press to what it lies on, such as a tree's row.
        enabled: root.shown && (root.clickable || root.regionsPressable)
        // The press takes the focus, to the region under it, before it is reported.
        onClicked: mouse => {
            const hit = root.question("aim", [(mouse.x - root.offsetX) / root.factor,
                                              (mouse.y - root.offsetY) / root.factor])
            if (root.pressable || (hit && root.walksRegions))
                root.forceActiveFocus(Qt.MouseFocusReason)
            root.press(mouse.x, mouse.y)
        }
    }

    // One handler for the picture: C++ finds the region under the pointer.
    HoverHandler {
        id: regionHover
        enabled: root.shown && (root.regionsPressable || root.regionsWatched) && root.regions.length > 0
        cursorShape: root.regionsPressable && root.pointedRegion >= 0 ? Qt.PointingHandCursor : Qt.ArrowCursor
    }

    Repeater {
        // The count, not the list: regions sent again keep their items.
        model: root.shown ? root.regions.length : 0

        Rectangle {
            id: region
            required property int index
            readonly property var modelData: root.regions[index] ?? ({"id": "", "x": 0, "y": 0, "width": 0, "height": 0,
                                                                      "label": ""})
            objectName: "region"
            x: root.offsetX + modelData.x * root.factor
            y: root.offsetY + modelData.y * root.factor
            width: modelData.width * root.factor
            height: modelData.height * root.factor
            color: "transparent"
            // A region the item cuts off is not drawn, and the keys pass over it.
            visible: x + width > 0 && x < root.width && y + height > 0 && y < root.height
            // Told apart by their form: the selected one has a thick outline, the one a press would hit a thin one, and
            // the focus adds a ring of its own around either.
            readonly property bool selected: modelData.id === root.selectedRegion && modelData.id !== ""
            readonly property bool pointed: root.regionsPressable && index === root.pointedRegion
            readonly property bool current: root.activeFocus && root.walksRegions && index === root.currentRegion
            border.width: selected ? 2 : pointed ? 1 : 0
            border.color: root.scheme.focus
            Accessible.role: Accessible.Button
            Accessible.name: root.regionName(index)
            Accessible.selected: selected
            Accessible.focused: current
            Accessible.onPressAction: root.activate(index)

            // The focus ring, 2 px outside the region and never past the picture's edges, which a cover fit cuts at.
            Rectangle {
                objectName: "regionFocus"
                readonly property real outerLeft: Math.max(0, region.x - 4)
                readonly property real outerTop: Math.max(0, region.y - 4)
                x: outerLeft - region.x
                y: outerTop - region.y
                width: Math.min(root.width, region.x + region.width + 4) - outerLeft
                height: Math.min(root.height, region.y + region.height + 4) - outerTop
                visible: region.current
                color: "transparent"
                border.width: 2
                border.color: root.scheme.focus
            }
        }
    }
}
