// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import "MorphShares.js" as Shares

// A grid: children row-major in its tracks, `gap` (a spacing step) apart; a child's span widens it. Without `tracks`
// it has `columns` equal stretch tracks, as wide by nature as `columns` times the widest cell. `place` lays every
// grid out itself, so both frontends share one rule.
MorphWidget {
    id: root

    property int columns: 1
    // The least width of a column in units while above 0: the grid shows as many of its `columns` as fit that width
    // (at least one), and its height follows the columns shown. Ignored with `tracks`. Set once.
    property int minColumnWidth: 0
    property int gap: 0
    // Where each cell's content sits in its row, a `ui::Align` index, which C++ also writes on each child as its
    // `crossAlign`.
    property int align: 0
    // The column tracks, each {kind, amount, align}: a `ui::Sizing` kind (0 content, 1 fixed, 2 stretch) and amount,
    // and a `ui::Align` index across the column. Empty gives `columns` equal stretch tracks of weight 1.
    property var tracks: []
    readonly property bool tracked: tracks.length > 0
    readonly property var placedTracks: {
        if (tracked)
            return tracks
        const equal = []
        for (let i = 0; i < Math.max(1, columns); ++i)
            equal.push({"kind": 2, "amount": 1, "align": 0})
        return equal
    }
    readonly property Item content: free
    // How many times `place` ran, for the tests that hold a burst of changes to one pass.
    property int placePasses: 0

    // Whether C++ runs `settleNow` for each `unsettled`, before the next frame; otherwise `Qt.callLater` does, as for a
    // grid a host's own component declares.
    property bool watched: false
    signal unsettled

    // Asks for `settleNow` once for everything that changes before it runs, never in the middle of a child's change.
    function settleLater() {
        if (root.watched)
            root.unsettled()
        else
            Qt.callLater(root.settleNow)
    }

    function settleNow() {
        root.place()
    }
    // Children a component declares in place are there before any change is.
    Component.onCompleted: {
        if (free.children.length > 0)
            root.settleLater()
    }

    // What the columns come to at their narrowest: fixed ones as they are, content ones as wide as their cells, and one
    // that stretches as narrow as its cells can be.
    needWidth: free.children.length > 0 ? free.narrowest : -1
    haveWidth: root.width
    contentMinimumWidth: root.needWidth
    overflowKind: "grid"
    implicitWidth: free.implicitWidth
    implicitHeight: free.implicitHeight

    onWidthChanged: place()
    onPlacedTracksChanged: place()
    onMinColumnWidthChanged: place()
    onGapChanged: place()

    // The spacing scale and the unit sizes feed every extent `place` computes.
    Connections {
        target: Theme
        function onUnitWidthChanged() {
            root.place()
        }
        function onUnitHeightChanged() {
            root.place()
        }
        function onSpaceChanged() {
            root.place()
        }
    }

    function naturalWidth(cell: Item): real {
        return Shares.naturalWidth(cell, cell as MorphItem, Theme.unitWidth)
    }

    function naturalHeight(cell: Item): real {
        return Shares.naturalHeight(cell, cell as MorphItem, Theme.unitHeight)
    }

    // Lays the shown cells out by the tracks, as the terminal does: row-major, a cell whose span does not fit the
    // rest of its row starting the next one. Fixed tracks take their amount, content tracks their widest one-track
    // cell, and stretch tracks share what is left by weight. Across its track a label-width cell keeps its natural
    // width at the track's start, centre or end, a text draws its text there, and any other cell fills the track, up
    // to its own maximum width. Without tracks the natural width is the terminal's: the widest cell, a span divided
    // out, times the columns, so a content-sized grid never squeezes its own cells. Down its row a cell sits by its own `alignSelf`, else the grid's `align`. C++ asks for it again whenever a cell's
    // implicit size, visibility, order or span changes.
    // How many of the equal columns fit @p width: n columns need n times the minimum plus n - 1 gaps, so n is at
    // most (width + gap) / (minimum + gap). The epsilon keeps an exactly fitting width at n when the quotient is not
    // exact in floating point.
    function shownColumns(width: real, columns: int, space: real, unit: real): int {
        if (root.tracked || root.minColumnWidth <= 0)
            return columns
        const fitting = Math.floor((width + space) / (root.minColumnWidth * unit + space) + 1e-6)
        return Math.max(1, Math.min(columns, fitting))
    }

    function place() {
        ++root.placePasses
        const space = Theme.spaceOf(root.gap)
        const allTracks = root.placedTracks
        const tracks = allTracks.length === root.shownColumns(root.width, allTracks.length, space, Theme.unitWidth)
                       ? allTracks : allTracks.slice(0, root.shownColumns(root.width, allTracks.length, space, Theme.unitWidth))
        const count = tracks.length
        const cells = []
        let column = 0
        let row = 0
        for (let i = 0; i < free.children.length; ++i) {
            const cell = free.children[i]
            if (!cell.visible)
                continue
            const widget = cell as MorphItem
            const span = Math.min(Math.max(widget ? widget.columnSpan : 1, 1), count)
            if (span > count - column) {
                ++row
                column = 0
            }
            cells.push({"item": cell, "column": column, "row": row, "span": span,
                        "declared": Math.min(Math.max(widget ? widget.columnSpan : 1, 1), allTracks.length)})
            column += span
        }

        const naturals = []
        for (let t = 0; t < count; ++t)
            naturals.push(0)
        for (const placed of cells) {
            if (placed.span === 1)
                naturals[placed.column] = Math.max(naturals[placed.column], root.naturalWidth(placed.item))
        }
        const widths = []
        let used = space * (count - 1)
        let natural = used
        let weights = 0
        for (let t = 0; t < count; ++t) {
            const track = tracks[t]
            const w = track.kind === 1 ? track.amount * Theme.unitWidth : track.kind === 0 ? naturals[t] : 0
            widths.push(w)
            used += w
            natural += track.kind === 2 ? naturals[t] : w
            if (track.kind === 2)
                weights += Math.max(1, track.amount)
        }
        const least = tracks.map((track, t) => track.kind === 2 ? 0 : widths[t])
        for (const placed of cells) {
            if (placed.span === 1 && tracks[placed.column].kind === 2) {
                const widget = placed.item as MorphItem
                least[placed.column] = Math.max(least[placed.column], placed.item.Layout.minimumWidth, 0,
                                                widget && widget.widthKind === 1 ? root.naturalWidth(widget) : 0)
            }
        }
        // Equal columns that reflow come down to one, so only that many are ever needed.
        const needed = !root.tracked && root.minColumnWidth > 0 ? [Math.max(0, ...least)] : least
        free.narrowest = needed.reduce((sum, wide) => sum + wide, space * (needed.length - 1))
        const left = Math.max(0, root.width - used)
        for (let t = 0; t < count; ++t) {
            const track = tracks[t]
            if (track.kind === 2)
                widths[t] = left * Math.max(1, track.amount) / weights
        }
        // A track's edges are whole pixels: a cell at a half pixel is drawn with its far edge a pixel out, where a
        // clipping ancestor cuts its border off, though the grid is exactly as wide as its columns need.
        const xs = []
        const rights = []
        let x = 0
        for (let t = 0; t < count; ++t) {
            xs.push(Math.round(x))
            rights.push(Math.round(x + widths[t]))
            x += widths[t] + space
        }

        const heights = []
        for (const placed of cells) {
            while (heights.length <= placed.row)
                heights.push(0)
            heights[placed.row] = Math.max(heights[placed.row], root.naturalHeight(placed.item))
        }
        const ys = []
        let y = 0
        for (let r = 0; r < heights.length; ++r) {
            ys.push(y)
            y += heights[r] + space
        }

        for (const placed of cells) {
            const cell = placed.item
            const widget = cell as MorphItem
            const room = rights[placed.column + placed.span - 1] - xs[placed.column]
            const across = tracks[placed.column].align
            let width = room
            if (widget && widget.fillsAcross === false)
                width = Math.min(root.naturalWidth(cell), room)
            else if (widget && widget.widthKind === 1)
                width = Math.min(root.naturalWidth(cell), room)
            else if (widget && widget.maxWidthUnits >= 0)
                width = Math.min(room, widget.maxWidthUnits * Theme.unitWidth)
            const spare = room - width
            cell.x = xs[placed.column] + (across === 3 ? spare : across === 2 ? Math.floor(spare / 2) : 0)
            cell.width = width
            if (root.tracked && cell.textAlign !== undefined && !cell.ownAlign)
                cell.textAlign = across === 3 ? Qt.AlignRight : across === 2 ? Qt.AlignHCenter : Qt.AlignLeft

            const rowHeight = heights[placed.row]
            const down = widget && widget.alignSelf >= 0 ? widget.alignSelf : root.align
            const most = widget && widget.maxHeightUnits >= 0 ? widget.maxHeightUnits * Theme.unitHeight : Infinity
            const height = down === 0 && !(widget && widget.heightKind === 1) ? Math.min(rowHeight, most)
                                                                               : Math.min(root.naturalHeight(cell),
                                                                                          rowHeight)
            const below = rowHeight - height
            cell.y = ys[placed.row] + (down === 3 ? below : down === 2 ? Math.floor(below / 2) : 0)
            cell.height = height
        }
        if (!root.tracked) {
            let unit = 0
            for (const placed of cells) {
                const covered = space * (placed.declared - 1)
                unit = Math.max(unit, Math.ceil(Math.max(0, root.naturalWidth(placed.item) - covered) / placed.declared))
            }
            natural = unit * allTracks.length + space * (allTracks.length - 1)
        }
        free.implicitWidth = Math.max(0, natural)
        free.implicitHeight = heights.length > 0 ? y - space : 0
    }

    Item {
        id: free
        // What the columns need at the least, as `place` finds it.
        property real narrowest: 0
        anchors.fill: parent
        onChildrenChanged: root.settleLater()
    }
}
