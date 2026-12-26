// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import "MorphShares.js" as Shares

// A column or a row: children in order along the axis, `gap` (a spacing step) apart. With `wrap` (a row only), the
// children fill lines in order and `place` lays them out instead of a GridLayout.
MorphWidget {
    id: root

    // 0 vertical, 1 horizontal; fixed at creation.
    property int axis: 0
    property int gap: 0
    // The spacing steps the children are inset by above and below, and at the sides.
    property int paddingV: 0
    property int paddingH: 0
    readonly property real insetY: Theme.spaceOf(root.paddingV)
    readonly property real insetX: Theme.spaceOf(root.paddingH)
    // Whether the stack can be the chosen entry of a list (C++ sets it with the first `selected`), and whether it is:
    // a selected one draws the accent's bar at its leading edge and is announced as a selected group.
    property bool selectable: false
    property bool selected: false
    // Across the axis (a `ui::Align` index, which C++ also writes on each child as its `crossAlign`) and along it
    // (a `ui::Justify` index: 0 start, 1 center, 2 end, 3 between).
    property int align: 0
    property int justify: 0
    // Whether the row's children continue on the next line when they do not fit; C++ sets it before it adopts any
    // child, so every child lands in the content the stack lays out with.
    property bool wrap: false
    // Whether the stack is the column the interpreter inserts around a list of nodes: a child that bleeds then reaches
    // past the padding of the stack's own container, so the stack passes that padding on besides its own.
    property bool passesBleed: false
    // Whether a 1 px rule in the scheme's divider colour is drawn between each two shown children of a column; the
    // rule takes 1 px of its own, so the children are `gap` plus that apart.
    property bool divided: false
    // Whether the stack is a row of actions (an overlay's footer, an action bar): its children are then the theme's
    // action gap apart, which is spacing step 2 while the theme sets none.
    property bool actionRow: false
    // The space between two children before the divider: the action gap of a row of actions, else the `gap` step.
    readonly property real stepLength: root.actionRow ? Theme.actionSpacing : Theme.spaceOf(root.gap)
    readonly property Item content: wrap ? free : layout

    // Whether C++ runs `settleNow` for each `unsettled`, before the next frame; otherwise `Qt.callLater` does, as for a
    // stack a host's own component declares.
    property bool watched: false
    signal unsettled

    // Asks for `settleNow` once for everything that changes before it runs, never in the middle of a child's change.
    function settleLater() {
        if (root.watched)
            root.unsettled()
        else
            Qt.callLater(root.settleNow)
    }

    // The children as the last settle found them. What the stack derives from its children reads these and not the
    // layout's own list, which changes with each child adopted or released: a burst of them is then one evaluation.
    property var members: []
    function settleNow() {
        const now = []
        for (const child of root.content.children)
            now.push(child)
        if (now.length !== root.members.length || now.some((child, index) => child !== root.members[index]))
            root.members = now
        root.place()
    }
    // Children a component declares in place are there before any change is.
    Component.onCompleted: {
        if (root.content.children.length > 0)
            root.settleLater()
        root.makeParts()
    }

    // The selection's bar and the dividers are made the first time the stack is selected or divided: most stacks are
    // neither, and every stack of a screen would otherwise carry both.
    property Item selectionBar: null
    property Item dividers: null
    function makeParts() {
        if (root.selectionBar === null && root.selected)
            root.selectionBar = selectionBarComponent.createObject(root) as Item
        if (root.dividers === null && root.divided)
            root.dividers = dividersComponent.createObject(root) as Item
    }
    onSelectedChanged: root.makeParts()
    onDividedChanged: root.makeParts()

    // The shown children, in order.
    readonly property var shownItems: {
        root.tally.visits += root.members.length
        return root.members.filter(object => (object as Item)?.visible ?? false)
    }
    // The shown children, counted as read.
    function shownOnes(): var {
        root.tally.visits += root.shownItems.length
        return root.shownItems
    }
    // How many children the stack's bindings read and how many times `place` ran, for the tests that hold the cost of
    // a change. A plain object, so a binding that counts does not depend on the count.
    readonly property var tally: ({"visits": 0})
    property int placePasses: 0

    // Under `between` the layout's spacing comes from the stack's length, so its implicit length along the axis would
    // feed that length back to a parent that sizes the stack from it, growing on every pass; the stack's own natural
    // length is the children's and the gaps' instead. The same holds while a child's width is a share of the stack's,
    // and while a child stretches along the axis: the layout's implicit length sums the shares, which follow the
    // length a parent derives from this one.
    implicitWidth: 2 * root.insetX + (root.wrap ? root.wrappedNaturalWidth
                                                : root.axis === 1 && (root.between || root.hasShare
                                                                      || root.stretchesAlong)
                                                  ? root.naturalLength : layout.implicitWidth)
    implicitHeight: 2 * root.insetY + (root.wrap ? free.implicitHeight
                                                : root.axis === 0 && (root.between || root.stretchesAlong)
                                                  ? root.naturalLength : layout.implicitHeight)

    // How low a column can be laid out: what a container that scrolls gives it at least.
    readonly property real leastHeight: root.axis === 0 && !root.wrap
        ? 2 * root.insetY + Shares.leastHeight(root.shownOnes(), root.stepLength + (root.divided ? 1 : 0),
                                               Theme.unitHeight)
        : 0

    // The widest a wrapping row's child ever needs: a wrapping row can be as narrow as that. A child that can be
    // narrower than its basis (a text that wraps, a stack of them) counts as that.
    readonly property real widestMinimum: {
        if (!root.wrap)
            return 0
        let widest = 0
        for (const object of root.shownOnes()) {
            const cell = object as Item
            if (cell)
                widest = Math.max(widest, root.minimumBasisOf(cell))
        }
        return widest
    }
    // How narrow the stack can be laid out: a wrapping row, as narrow as its widest child; a column, the same; a row
    // that does not wrap, its children side by side.
    shrinkWidth: 2 * root.insetX + (root.wrap ? root.widestMinimum : root.shrunkContent)
    readonly property real shrunkContent: {
        if (root.wrap)
            return 0
        let along = 0
        let across = 0
        let shown = 0
        for (const object of root.shownOnes()) {
            const child = object as Item
            if (!child)
                continue
            const least = root.minimumBasisOf(child)
            along += least
            across = Math.max(across, least)
            ++shown
        }
        return root.axis === 1 ? along + root.gapLength * Math.max(0, shown - 1) : across
    }
    // The width the children ask for however wide the stack is laid out, or -1 while none of them has such a width
    // (their own implicit widths are then the stack's): a row's children together, as `naturalLength` counts them,
    // a column takes the widest, with the gaps and the padding.
    widthFreeNatural: {
        if (root.wrap)
            return -1
        // Asked before any implicit width is read: a stack without such a child then does not follow its children's
        // widths here.
        if (!root.shownOnes().some(object => ((object as MorphItem)?.widthFreeNatural ?? -1) >= 0))
            return -1
        let across = 0
        for (const object of root.shownOnes()) {
            const child = object as MorphItem
            if (!child)
                continue
            const free = child.widthFreeNatural
            across = Math.max(across, free >= 0 ? free : child.implicitWidth)
        }
        return 2 * root.insetX + (root.axis === 1 ? root.naturalAlong(child => {
                                                        const free = (child as MorphItem)?.widthFreeNatural ?? -1
                                                        return free >= 0 ? free : child.implicitWidth
                                                    }) : across)
    }
    // The content's minimum across the width, and the width there is inside the padding.
    needWidth: root.wrap ? root.widestMinimum : root.axis === 1 && root.between ? root.naturalLength
                                                                       : layout.Layout.minimumWidth
    haveWidth: root.width - 2 * root.insetX
    contentMinimumWidth: 2 * root.insetX + root.needWidth
    overflowKind: root.axis === 1 ? "row" : "column"

    // The widest child whose minimum alone exceeds the width inside the padding, or empty.
    function overflowChild(): string {
        let found = ""
        let widest = root.haveWidth
        for (const object of root.shownOnes()) {
            const child = object as MorphItem
            if (!child)
                continue
            const least = root.wrap ? root.minimumBasisOf(child) : child.Layout.minimumWidth
            if (least > widest) {
                widest = least
                found = child.objectName
            }
        }
        return found
    }

    defaultRole: root.selectable ? Accessible.Grouping : Accessible.Client
    Accessible.selectable: root.selectable
    Accessible.selected: root.selected

    onWidthChanged: place()
    onWrapChanged: settleLater()
    // A theme may change what a gap or an inset is worth without changing a child's size.
    onStepLengthChanged: place()
    onInsetXChanged: place()
    onGapChanged: place()
    onPaddingHChanged: place()
    onAlignChanged: place()
    onJustifyChanged: place()

    // Whether a shown child stretches along the axis: its sizing there is `stretch`, or it is a content-sized spacer,
    // which counts as a stretch of weight 1. @p child is untyped because only a spacer declares `expandsByDefault`.
    function stretchesIn(child: var): bool {
        if (!child || !child.visible)
            return false
        const kind = root.axis === 0 ? child.heightKind : child.widthKind
        return kind === 2 || (kind === 0 && child["expandsByDefault"] === true)
    }
    // A stretching child's weight along the axis: its amount, at least 1; a spacer's is 1.
    function weightIn(child: var): real {
        const kind = root.axis === 0 ? child.heightKind : child.widthKind
        return kind === 2 ? Math.max(1, root.axis === 0 ? child.heightAmount : child.widthAmount) : 1
    }
    // Whether a shown child stretches along the axis, or a row's child takes a share of its spare width. Without
    // one, the layout keeps its natural length on the axis and packs the children at the start: given more, a layout
    // would hand the spare length to the gaps between them.
    readonly property bool stretchesAlong: {
        if (root.wrap)
            return false
        for (const child of root.shownOnes()) {
            if (root.stretchesIn(child) || (root.axis === 1 && child?.visible && child.takesShare))
                return true
        }
        return false
    }

    // Packed along the axis at its natural length, where `justify` puts it; for `between`, at full length with the
    // spare length in the spacing: a layout given more length would hand it to the cells, not the gaps.
    readonly property bool packed: !root.stretchesAlong && root.justify !== 3
    readonly property bool between: !root.stretchesAlong && root.justify === 3
    // The shown children's lengths along the axis, as the layout sizes a child that does not stretch. A child that is
    // a share of the stack's width counts at that share. Empty while `between` does not divide the spare length by them.
    readonly property var shownLengths: root.between ? root.lengthsOf(true) : []
    // Whether a shown child along a row is a share of the row's width.
    readonly property bool hasShare: {
        if (root.axis !== 1 || root.wrap)
            return false
        for (const object of root.shownOnes()) {
            const child = object as MorphItem
            if (child && child.widthKind === 3)
                return true
        }
        return false
    }
    function lengthsOf(useShare: bool): var {
        const lengths = []
        for (const object of root.shownOnes()) {
            // The Layout attached type needs an Item.
            const child = object as Item
            if (!child)
                continue
            lengths.push(root.lengthOf(child, useShare))
        }
        return lengths
    }
    // A shown child's length along the axis as the layout sizes it, within its bounds. A stretching child's
    // preferred length is its share, which follows this stack's length, so it is never read here.
    function lengthOf(child: Item, useShare: bool): real {
        const widget = child as MorphItem
        const shared = root.axis === 1 && widget && widget.widthKind === 3
        // A share's preferred width is not read for the natural length: it follows this stack's width, which a
        // parent may derive from the natural length.
        // A content-sized or stretching widget's preferred length is its share, which this stack computes from the
        // lengths read here, so it is not read for them: only a fixed length, or a percent share that is wanted, is.
        const kind = widget ? (root.axis === 0 ? widget.heightKind : widget.widthKind) : -1
        const reads = !widget || kind === 1 || (shared && useShare)
        const preferred = !reads || root.stretchesIn(child) ? -1
                          : root.axis === 0 ? child.Layout.preferredHeight : child.Layout.preferredWidth
        const implicit = root.axis === 0 ? child.implicitHeight : child.implicitWidth
        // A share's floor follows this stack's width, so the natural length reads the minimum without it.
        const least = shared && !useShare ? widget.baseMinimumWidth
                      : root.axis === 0 ? child.Layout.minimumHeight : child.Layout.minimumWidth
        return Math.min(Math.max(preferred >= 0 ? preferred : implicit, Math.max(0, least)), root.mostOf(child))
    }
    // A child's maximum length along the axis; unbounded while it has none.
    function mostOf(child: Item): real {
        const most = root.axis === 0 ? child.Layout.maximumHeight : child.Layout.maximumWidth
        return most >= 0 ? most : Infinity
    }
    // A child's minimum length along the axis.
    function leastOf(child: Item): real {
        return Math.max(0, root.axis === 0 ? child.Layout.minimumHeight : child.Layout.minimumWidth)
    }
    // Whether the stack is the shell's expanded head bar, whose gap the theme's `head.paddingY` sets while it is
    // above 0: the bar has no other gap, so the token is the space above and below its line.
    property bool headBar: false
    readonly property real gapLength: (root.headBar && Theme.headPaddingY > 0 ? Theme.headPaddingY
                                                                               : root.stepLength) +
                                      (root.divided && !root.wrap ? 1 : 0)
    // What the stack asks of its parent along the axis: the children's natural lengths and the gaps, where the
    // stretching children together ask for what lets each hold its natural. 0 while the layout's own implicit length
    // is asked instead, so a stack of children that keep their own lengths does not follow each of them here.
    readonly property real naturalLength: {
        if (root.wrap || !(root.between || root.hasShare || root.stretchesAlong))
            return 0
        return root.naturalAlong(child => root.axis === 0 ? child.implicitHeight : child.implicitWidth)
    }

    // The shown children's natural lengths along the axis, and the gaps: a child that does not stretch counts as
    // the layout sizes it, and the stretching children, which share what is left by weight, ask for
    // `W * max(n / w)` together, where `n` is a child's natural within its bounds and `w` its weight, and `W` the
    // sum of the weights, so that each share is at least its child's natural. With one stretching child that is its
    // natural. @p natural gives a stretching child's natural along the axis.
    function naturalAlong(natural: var): real {
        let others = 0
        const stretching = []
        let shown = 0
        for (const object of root.shownOnes()) {
            const child = object as Item
            if (!child)
                continue
            ++shown
            if (root.stretchesIn(child)) {
                stretching.push({"natural": Math.min(Math.max(natural(child), root.leastOf(child)), root.mostOf(child)),
                                    "weight": root.weightIn(child)})
            } else {
                others += root.lengthOf(child, false)
            }
        }
        return others + Shares.stretchNatural(stretching) + root.gapLength * Math.max(0, shown - 1)
    }

    // The length each shown child along the axis has, aligned with `shownItems`: -1 for a child that does not stretch,
    // else its share. The stretching children share what the fixed, percent and content children and the gaps leave
    // of the length inside the padding, by weight, from zero. Empty while no child stretches, as in a wrapping row.
    readonly property var stretchShares: root.shares.list
    // The shares in order, and by child.
    readonly property var shares: root.stretchesAlong ? root.computeShares() : root.noShares
    readonly property var noShares: ({"list": [], "byChild": new Map()})
    function computeShares(): var {
        const list = []
        const byChild = new Map()
        const sharing = []
        const owners = []
        let used = 0
        let shown = 0
        for (const object of root.shownOnes()) {
            const child = object as Item
            list.push(-1)
            if (!child)
                continue
            ++shown
            if (root.stretchesIn(child)) {
                sharing.push({"weight": root.weightIn(child), "minimum": root.leastOf(child),
                                 "maximum": root.mostOf(child)})
                owners.push({"index": list.length - 1, "child": child})
            } else {
                used += root.lengthOf(child, true)
            }
        }
        const length = root.axis === 0 ? root.height - 2 * root.insetY : root.width - 2 * root.insetX
        const given = Shares.shareByWeight(sharing, length - used - root.gapLength * Math.max(0, shown - 1))
        for (let i = 0; i < owners.length; ++i) {
            list[owners[i].index] = given[i]
            byChild.set(owners[i].child, given[i])
        }
        return {"list": list, "byChild": byChild}
    }
    // The share of @p child along @p along (0 down a column, 1 along a row), or -1 when this stack does not size the
    // child that way. Looked up, since every child asks.
    function shareOf(child: Item, along: int): real {
        if (along !== root.axis || !root.stretchesAlong)
            return -1
        return root.shares.byChild.get(child) ?? -1
    }
    readonly property real betweenSpacing: {
        const count = root.shownLengths.length
        if (count < 2)
            return root.gapLength
        const used = root.shownLengths.reduce((sum, length) => sum + length, 0)
        const length = root.axis === 0 ? root.height - 2 * root.insetY : root.width - 2 * root.insetX
        return Math.max(root.gapLength, (length - used) / (count - 1))
    }

    // A wrapping row's natural width: its shown children's one-line widths and the gaps between those with a basis. A
    // binding on the children alone, not a value `place` writes, so asking a row for its width never lays it out, and
    // the width it was last laid out at has no part in it.
    readonly property real wrappedNaturalWidth: {
        if (!root.wrap)
            return 0
        const space = root.stepLength
        let natural = 0
        for (const object of root.shownOnes()) {
            const cell = object as Item
            if (!cell)
                continue
            if (natural > 0 && root.naturalBasisOf(cell) > 0)
                natural += space
            natural += root.naturalWidth(cell)
        }
        return natural
    }

    function leadOf(spare: real): real {
        return root.justify === 1 ? Math.max(0, spare) / 2 : root.justify === 2 ? Math.max(0, spare) : 0
    }

    function naturalWidth(cell: Item): real {
        return Shares.naturalWidth(cell, cell as MorphItem, Theme.unitWidth)
    }

    function naturalHeight(cell: Item): real {
        return Shares.naturalHeight(cell, cell as MorphItem, Theme.unitHeight)
    }

    // A child's basis along a wrapping row, whatever the row's width: a stretch child's minimum width, no more than its
    // natural width when it has one (it needs no more room than it fills), else its natural width, within its bounds.
    function naturalBasisOf(cell: Item): real {
        const widget = cell as MorphItem
        let basis = root.naturalWidth(cell)
        if (widget && widget.widthKind === 2) {
            const least = widget.minWidthUnits * Theme.unitWidth
            basis = widget.minWidthUnits <= 0 ? cell.implicitWidth
                                             : cell.implicitWidth > 0 ? Math.min(least, cell.implicitWidth) : least
            if (widget.maxWidthUnits >= 0)
                basis = Math.min(basis, widget.maxWidthUnits * Theme.unitWidth)
        }
        return basis
    }

    // A child's basis or, where it can be narrower, the narrowest it can be.
    function minimumBasisOf(cell: Item): real {
        const basis = root.naturalBasisOf(cell)
        const widget = cell as MorphItem
        return widget && widget.shrinkWidth >= 0 ? Math.min(basis, widget.shrinkWidth) : basis
    }

    // The same as the basis, at most the row's width.
    function basisOf(cell: Item): real {
        return Math.min(root.naturalBasisOf(cell), root.width - 2 * root.insetX)
    }

    // Lays a wrapping row out: children fill lines in order, a child starting a new line when its basis, and a gap,
    // does not fit after those already on the line (a line holds one child at least, and a child with no basis takes
    // no gap and never starts a line). On a line the stretch children share the spare width by weight, each stopping
    // at its maximum; a line without one places it by `justify`. A line is as tall as its tallest child, which the
    // row's `align`, or the child's own, places down it; lines are a gap apart. C++ asks for it again whenever
    // a child's implicit size, visibility or order changes.
    function place() {
        if (!root.wrap)
            return
        ++root.placePasses
        const space = root.stepLength
        const lineWidth = root.width - 2 * root.insetX
        const cells = []
        for (let i = 0; i < free.children.length; ++i) {
            const cell = free.children[i]
            if (!cell.visible)
                continue
            const basis = root.basisOf(cell)
            cells.push({"item": cell, "basis": basis, "width": basis})
        }
        if (lineWidth <= 0) {
            free.implicitHeight = 0
            return
        }

        const lines = cells.length > 0 ? [{"cells": [], "used": 0}] : []
        for (const placed of cells) {
            let line = lines[lines.length - 1]
            const gap = line.used > 0 && placed.basis > 0 ? space : 0
            if (placed.basis > 0 && line.used > 0 && line.used + gap + placed.basis > lineWidth) {
                line = {"cells": [], "used": 0}
                lines.push(line)
            }
            line.used += (line.used > 0 && placed.basis > 0 ? space : 0) + placed.basis
            line.cells.push(placed)
        }

        let y = 0
        for (let l = 0; l < lines.length; ++l) {
            const members = lines[l].cells
            let spare = Math.max(0, lineWidth - lines[l].used)
            // The stretch children share the spare width; one that reaches its maximum leaves the rest to the others.
            let open = members.filter(m => (m.item as MorphItem) && (m.item as MorphItem).widthKind === 2
                                           && m.basis > 0)
            while (spare > 0 && open.length > 0) {
                let weights = 0
                for (const m of open)
                    weights += Math.max(1, (m.item as MorphItem).widthAmount)
                let given = 0
                const stillOpen = []
                for (const m of open) {
                    const widget = m.item as MorphItem
                    const room = widget.maxWidthUnits >= 0 ? Math.max(0, widget.maxWidthUnits * Theme.unitWidth - m.width)
                                                           : Infinity
                    const share = Math.min(spare * Math.max(1, widget.widthAmount) / weights, room)
                    m.width += share
                    given += share
                    if (share < room)
                        stillOpen.push(m)
                }
                spare -= given
                open = given > 0.01 ? stillOpen : []
            }
            let lead = 0
            let extra = 0
            if (spare > 0) {
                if (root.justify === 1)
                    lead = spare / 2
                else if (root.justify === 2)
                    lead = spare
                else if (root.justify === 3) {
                    // The gaps are those between the children that have a width.
                    const wide = members.filter(m => m.basis > 0).length
                    extra = wide > 1 ? spare / (wide - 1) : 0
                }
            }

            let x = lead
            let height = 0
            let counted = 0
            for (const m of members) {
                m.item.width = m.width
                m.height = root.naturalHeight(m.item)
                height = Math.max(height, m.height)
            }
            for (const m of members) {
                const cell = m.item
                const widget = cell as MorphItem
                if (counted > 0 && m.basis > 0)
                    x += space + extra
                const down = widget && widget.alignSelf >= 0 ? widget.alignSelf : root.align
                const fixed = widget && widget.heightKind === 1
                const most = widget && widget.maxHeightUnits >= 0 ? widget.maxHeightUnits * Theme.unitHeight : Infinity
                const size = down === 0 && !fixed ? Math.min(height, most) : Math.min(m.height, height)
                const below = height - size
                cell.x = x
                cell.y = y + (down === 3 ? below : down === 2 ? Math.floor(below / 2) : 0)
                cell.height = size
                x += m.width
                if (m.basis > 0)
                    ++counted
            }
            y += height + (l < lines.length - 1 ? space : 0)
        }
        free.implicitHeight = y
    }

    // The selection's bar: 3 px at the leading edge down the whole height, over the surface's background (z -1) and
    // under the children, with the surface's own leading corners.
    Component {
        id: selectionBarComponent

        Rectangle {
            objectName: "selectionBar"
            z: -0.5
            visible: root.selected
            x: root.LayoutMirroring.enabled ? root.width - width : 0
            width: 3
            height: root.height
            color: root.scheme.accent
            topLeftRadius: root.LayoutMirroring.enabled ? 0 : root.surfaceRadius
            bottomLeftRadius: root.LayoutMirroring.enabled ? 0 : root.surfaceRadius
            topRightRadius: root.LayoutMirroring.enabled ? root.surfaceRadius : 0
            bottomRightRadius: root.LayoutMirroring.enabled ? root.surfaceRadius : 0
        }
    }

    // A rule after each shown child but the last, centred in the gap that is left of the rule's own pixel: a
    // horizontal rule below a column's child, a vertical one beside a row's.
    Component {
        id: dividersComponent

        Repeater {
            objectName: "dividers"
            model: root.divided && !root.wrap ? root.shownItems : []
            delegate: Rectangle {
                required property Item modelData
                required property int index
                parent: root
                visible: index < root.shownItems.length - 1
                x: root.axis === 0 ? 0 : layout.x + modelData.x + modelData.width + (layout.columnSpacing - 1) / 2
                y: root.axis === 0 ? layout.y + modelData.y + modelData.height + (layout.rowSpacing - 1) / 2 : layout.y
                width: root.axis === 0 ? root.width : 1
                height: root.axis === 0 ? 1 : layout.height
                color: root.scheme.divider
            }
        }
    }

    Item {
        id: free
        anchors.fill: parent
        anchors.leftMargin: root.insetX
        anchors.rightMargin: root.insetX
        anchors.topMargin: root.insetY
        anchors.bottomMargin: root.insetY
        visible: root.wrap
        onChildrenChanged: root.settleLater()
    }

    GridLayout {
        id: layout
        // What a bleeding child reaches past: the stack's horizontal padding, and the container's it passes on.
        readonly property real childBleedInset: root.insetX + (root.passesBleed ? root.bleedInset : 0)
        visible: !root.wrap
        onChildrenChanged: root.settleLater()
        x: root.insetX + (root.axis === 1 && root.packed ? root.leadOf(root.width - 2 * root.insetX - width) : 0)
        y: root.insetY + (root.axis === 0 && root.packed ? root.leadOf(root.height - 2 * root.insetY - height) : 0)
        width: root.axis === 1 && root.packed ? implicitWidth : root.width - 2 * root.insetX
        height: root.axis === 0 && root.packed ? implicitHeight : root.height - 2 * root.insetY
        flow: root.axis === 0 ? GridLayout.TopToBottom : GridLayout.LeftToRight
        rowSpacing: root.axis === 0 && root.between ? root.betweenSpacing : root.gapLength
        columnSpacing: root.axis === 1 && root.between ? root.betweenSpacing : root.gapLength
    }
}
