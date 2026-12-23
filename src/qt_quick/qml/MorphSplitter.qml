// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls

// Panes side by side, or one above the other, with handles between them. Sizes are in units along the axis; an
// empty list, or one whose length is not the pane count, shares the space equally. A drag reports every pane's
// size once the user lets go.
//
// Each handle is also a Tab stop, a `Separator` node named "Resize panes" whose description is the share of its two
// panes the first one has. The arrow keys along the axis move it by a unit, Home and End as far as it goes toward
// the start and the end, and each move reports every pane's size as a drag does. The stop is the splitter's, laid
// over the handle, so a restyled handle keeps it.
MorphWidget {
    id: root

    // 0 vertical (panes top to bottom), 1 horizontal; fixed at creation.
    property int axis: 1
    property var sizes: []
    // Whether the user has dragged a handle: from then on the panes keep the sizes the user gave them.
    property bool userSized: false
    readonly property Item content: split
    readonly property real unit: root.axis === 0 ? Theme.unitHeight : Theme.unitWidth

    function apply() {
        const panes = split.contentChildren
        const given = root.sizes && root.sizes.length === panes.length
        const total = root.axis === 0 ? split.height : split.width
        // Without sizes, a content-sized splitter keeps each pane at its own size: an equal share of the panes' total
        // would cut the widest one short.
        const along = root.axis === 0 ? root.heightKind : root.widthKind
        if (!given && (total <= 0 || along === 0))
            return
        if (!given && root.axis === 1) {
            root.applyOwn(panes, total)
            return
        }
        for (let i = 0; i < panes.length; ++i) {
            const size = given ? root.sizes[i] * root.unit : total / Math.max(1, panes.length)
            // Sizes, or an equal share, leave no pane to fill; a pane that did before stops.
            panes[i].SplitView.fillWidth = false
            if (root.axis === 0)
                panes[i].SplitView.preferredHeight = size
            else
                panes[i].SplitView.preferredWidth = size
        }
    }

    // @p size held within the width bounds @p pane gives.
    function boundedWidth(pane: var, size: real): real {
        let bounded = size
        if (pane.minWidthUnits >= 0)
            bounded = Math.max(bounded, pane.minWidthUnits * root.unit)
        if (pane.maxWidthUnits >= 0)
            bounded = Math.min(bounded, pane.maxWidthUnits * root.unit)
        return bounded
    }

    // Without sizes, a horizontal splitter places each pane by its own width: a fixed one in units, a percent one as a
    // share of the splitter's width, and the rest, a content pane counting as a stretch of weight 1, share what is
    // left by weight. The heaviest of those fills, so rounding never leaves a gap.
    function applyOwn(panes: var, total: real) {
        const fixedSize = []
        const weightOf = []
        let taken = Math.max(0, panes.length - 1) * root.handleExtent
        let weights = 0
        let heaviest = -1
        let heaviestWeight = 0
        for (let i = 0; i < panes.length; ++i) {
            const kind = panes[i].widthKind ?? 0
            const amount = panes[i].widthAmount ?? 0
            if (kind === 1 || kind === 3) {
                const size = root.boundedWidth(panes[i], kind === 1 ? amount * root.unit : amount / 100 * total)
                fixedSize.push(size)
                weightOf.push(0)
                taken += size
            } else {
                const weight = kind === 2 ? Math.max(1, amount) : 1
                fixedSize.push(-1)
                weightOf.push(weight)
                weights += weight
                if (weight > heaviestWeight) {
                    heaviest = i
                    heaviestWeight = weight
                }
            }
        }
        const left = Math.max(0, total - taken)
        for (let i = 0; i < panes.length; ++i) {
            const size = fixedSize[i] >= 0 ? fixedSize[i]
                                           : root.boundedWidth(panes[i], left * weightOf[i] / Math.max(1, weights))
            panes[i].SplitView.fillWidth = i === heaviest
            panes[i].SplitView.preferredWidth = size
        }
    }

    function currentSizes(): var {
        const out = []
        const panes = split.contentChildren
        for (let i = 0; i < panes.length; ++i)
            out.push(Math.round((root.axis === 0 ? panes[i].height : panes[i].width) / root.unit))
        return out
    }

    // The handle's part, `MorphSplitterHandle` or its restyle, which C++ passes at creation; the split view makes one
    // per gap.
    property Component handle: null
    // The first handle the split view made, or null while there is none.
    property Item handleItem: null
    // The room a handle takes between two panes: its implicit extent along the axis.
    readonly property real handleExtent: root.handleItem ? (root.axis === 0 ? root.handleItem.implicitHeight
                                                                             : root.handleItem.implicitWidth) : 0

    // Tells each handle the split view made its axis and scheme. The handles are the split view's own children that
    // declare `axis`; the panes are in its content item. Neither `contentItem` nor `background` is read to tell them
    // apart: reading a deferred one makes it, which adds a child and calls this again.
    function dressHandles() {
        let first = null
        for (let i = 0; i < split.children.length; ++i) {
            const child = split.children[i]
            if (!("axis" in child))
                continue
            child.axis = root.axis
            child.scheme = Qt.binding(() => root.scheme)
            if (!root.hasKeyStop(child))
                keyStop.createObject(child)
            if (first === null)
                first = child
        }
        root.handleItem = first
    }

    function hasKeyStop(handle: Item): bool {
        for (const child of handle.children) {
            if (child.objectName === "splitterKeys")
                return true
        }
        return false
    }

    // A pane's extent along the axis, and its position in the split view.
    function extentOf(pane: Item): real {
        return root.axis === 0 ? pane.height : pane.width
    }
    function startOf(pane: Item): real {
        const at = pane.mapToItem(split, 0, 0)
        return root.axis === 0 ? at.y : at.x
    }

    // The gap @p handle sits in: the index of the pane before it, or -1. Found by position, since the split view
    // makes and orders its handles as panes come and go.
    function gapOf(handle: Item): int {
        const panes = split.contentChildren
        const at = root.axis === 0 ? handle.y + handle.height / 2 : handle.x + handle.width / 2
        let best = -1
        let bestDistance = Infinity
        for (let i = 0; i + 1 < panes.length; ++i) {
            const middle = (root.startOf(panes[i]) + root.extentOf(panes[i]) + root.startOf(panes[i + 1])) / 2
            const distance = Math.abs(middle - at)
            if (distance < bestDistance) {
                best = i
                bestDistance = distance
            }
        }
        return best
    }

    // The share of its two panes that the one before @p handle has, as a whole percentage, for its description.
    function shareOf(handle: Item): string {
        const gap = root.gapOf(handle)
        if (gap < 0)
            return ""
        const panes = split.contentChildren
        const both = root.extentOf(panes[gap]) + root.extentOf(panes[gap + 1])
        return both > 0 ? Math.round(100 * root.extentOf(panes[gap]) / both) + "%" : ""
    }

    // Moves @p handle for @p key: an arrow along the axis by a unit, Home and End as far as the panes' least sizes
    // let it. The two panes beside it trade the room; every pane's size is reported, as at the end of a drag.
    function moveHandle(handle: Item, key: int): bool {
        const gap = root.gapOf(handle)
        if (gap < 0)
            return false
        const panes = split.contentChildren
        const before = panes[gap]
        const after = panes[gap + 1]
        const both = root.extentOf(before) + root.extentOf(after)
        const least = pane => root.axis === 0 ? (pane.SplitView.minimumHeight ?? 0) : (pane.SplitView.minimumWidth ?? 0)
        const most = pane => {
            const bound = root.axis === 0 ? pane.SplitView.maximumHeight : pane.SplitView.maximumWidth
            return bound === undefined || bound < 0 ? Infinity : bound
        }
        // Both panes keep within their least and their most sizes, as SplitView holds them.
        const lowest = Math.max(least(before), both - most(after))
        const highest = Math.max(lowest, Math.min(most(before), both - least(after)))
        const back = root.axis === 0 ? Qt.Key_Up : Qt.Key_Left
        const forth = root.axis === 0 ? Qt.Key_Down : Qt.Key_Right
        let target
        if (key === back)
            target = root.extentOf(before) - root.unit
        else if (key === forth)
            target = root.extentOf(before) + root.unit
        else if (key === Qt.Key_Home)
            target = lowest
        else if (key === Qt.Key_End)
            target = highest
        else
            return false
        target = Math.max(lowest, Math.min(highest, target))
        // A key that moves nothing reports nothing.
        if (Math.abs(target - root.extentOf(before)) < 0.5)
            return true
        if (root.axis === 0) {
            before.SplitView.preferredHeight = target
            after.SplitView.preferredHeight = both - target
        } else {
            before.SplitView.preferredWidth = target
            after.SplitView.preferredWidth = both - target
        }
        const sizes = root.currentSizes()
        sizes[gap] = Math.round(target / root.unit)
        sizes[gap + 1] = Math.round((both - target) / root.unit)
        root.userSized = true
        root.fire("resize", sizes)
        return true
    }

    // One handle's keyboard stop, made as a child of the handle and laid over it.
    Component {
        id: keyStop

        Item {
            id: stop
            objectName: "splitterKeys"
            anchors.fill: parent
            activeFocusOnTab: true
            Accessible.role: Accessible.Separator
            Accessible.name: "Resize panes"
            Accessible.description: stop.parent ? root.shareOf(stop.parent) : ""
            Accessible.focusable: true
            Keys.onPressed: event => {
                if (stop.parent && root.moveHandle(stop.parent, event.key))
                    event.accepted = true
            }

            // The focus ring, around the handle, while the stop has the keyboard focus.
            Rectangle {
                objectName: "splitterFocus"
                visible: stop.activeFocus
                anchors.fill: parent
                anchors.margins: -2
                color: "transparent"
                border.width: 2
                border.color: root.scheme.focus
                radius: 2
            }
        }
    }

    // What a pane adds to the splitter's natural length when `sizes` does not place it. A horizontal splitter that is
    // given its width by its container reads no width from a pane that is sized by the splitter (fixed in units, or a
    // share or a stretch): such a pane's implicit width can follow the width it is given, and the splitter's own
    // implicit width would then grow with it on every layout pass.
    function paneAlong(pane: var): real {
        if (root.axis === 0)
            return pane.implicitHeight
        const kind = pane.widthKind ?? 0
        if (kind === 1)
            return pane.widthAmount * root.unit
        if ((kind === 2 || kind === 3) && root.widthKind !== 0)
            return 0
        return pane.implicitWidth
    }

    // What the panes ask for: along the axis, each pane's size in units when `sizes` matches the pane count and its
    // implicit extent otherwise, plus the handles between them; across, the largest pane's implicit extent. A
    // SplitView's own implicit size is 0x0, so a splitter sized `content` would otherwise have no area.
    readonly property var paneExtents: {
        const panes = split.contentChildren
        const given = root.sizes && root.sizes.length === panes.length
        let along = Math.max(0, panes.length - 1) * root.handleExtent
        let across = 0
        for (let i = 0; i < panes.length; ++i) {
            const pane = panes[i]
            along += given ? root.sizes[i] * root.unit : root.paneAlong(pane)
            across = Math.max(across, root.axis === 0 ? pane.implicitWidth : pane.implicitHeight)
        }
        return [along, across]
    }

    // What the panes' own sizing comes to; applying again when it changes keeps a pane sized by a late `setLayout`.
    readonly property string paneSizing: {
        const keys = []
        for (const pane of split.contentChildren)
            keys.push([pane.widthKind, pane.widthAmount, pane.minWidthUnits, pane.maxWidthUnits].join(","))
        return keys.join(";")
    }
    onPaneSizingChanged: {
        if (!root.userSized)
            root.apply()
    }
    onSizesChanged: apply()
    implicitWidth: root.axis === 0 ? paneExtents[1] : paneExtents[0]
    implicitHeight: root.axis === 0 ? paneExtents[0] : paneExtents[1]

    SplitView {
        id: split
        anchors.fill: parent
        orientation: root.axis === 0 ? Qt.Vertical : Qt.Horizontal
        handle: root.handle
        onChildrenChanged: root.dressHandles()
        // The share is re-applied as the split view's length changes, until the user drags: panes are adopted while
        // the splitter is still small, and a share applied then would stay that small.
        onWidthChanged: {
            if (root.axis === 1 && !root.userSized)
                root.apply()
        }
        onHeightChanged: {
            if (root.axis === 0 && !root.userSized)
                root.apply()
        }
        onResizingChanged: {
            if (!resizing) {
                root.userSized = true
                root.fire("resize", root.currentSizes())
            }
        }
    }
}
