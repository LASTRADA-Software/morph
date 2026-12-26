// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick

// Points or bars against a numeric axis, with reference lines and bands, painted on one Canvas from the ChartData the
// C++ widget writes as `chart`. Every text arrives formatted and every position is already on the axis's scale (a
// logarithm on a logarithmic axis); positions are only mapped linearly here. The axis labels (the reference lines'
// when there are no ticks and three or more lines label the axis, else the ticks) sit in a gutter at the left, the
// horizontal axis's ticks and the points' labels in a row below the plot, and the legend below that when there are
// two or more series. The bands are painted under everything, translucent in their tone with a solid edge. A series is told apart by
// its shape as well as its colour, a marked point by a cross no series uses, and a clipped point by an open triangle
// at the edge it lies beyond, so nothing rests on colour alone. The bars of several series stand side by side at each
// position, in series order, and are told apart by that place as well as by colour; stacked, they stand on one another.
// A histogram's bins span their edges, and a box is outlined between its quartiles with its median and whiskers.
MorphWidget {
    id: root

    // {xMin, xMax, yMin, yMax, barSlot, stacked, yLabel, ticks: [{value, text}], xTicks: [{value, text}],
    //  lines: [{value, label, tone, style}], xLines: [{value, label, tone, style}], bands: [{from, to, label, tone}],
    //  series: [{label, joined, style, points: [{x, y, gap, clip, xLabel, tone, note, xTo, base, box}]}]}; tone -1 is
    //  none, clip 0 none, 1 below, 2 above, a line's style 0 solid, 1 dashed, 2 dotted, a series' style 0 line, 1 bars,
    //  2 histogram, 3 box. `xTicks`, `xLines`, `bands` and `stacked` may be absent, which draws none; a point's `xTo`
    //  (a bin's upper edge), `base` (a stacked bar's start) and `box` ({low, q1, q3, high}) are present only where
    //  they apply.
    property var chart: ({})
    property string summary: ""

    // A content-sized chart is wide and tall enough to read before any sizing.
    implicitWidth: 40 * Theme.unitWidth
    implicitHeight: 8 * Theme.unitHeight

    defaultName: summary
    defaultRole: Accessible.Chart
    // The summary is read once: as the name when the document names none, else as the description.
    Accessible.description: a11yName !== "" && a11yName !== summary ? summary : ""

    onChartChanged: canvas.requestPaint()
    // Every colour the canvas paints in: a theme writes its colours into the scheme the chart already holds, and a canvas
    // follows no binding.
    readonly property list<color> inks: [root.scheme.text, root.scheme.muted, root.scheme.chart1, root.scheme.chart2,
        root.scheme.chart3, root.scheme.chart4, root.scheme.neutral, root.scheme.info, root.scheme.success,
        root.scheme.warn, root.scheme.error]
    onInksChanged: canvas.requestPaint()
    // The font and the units, which a canvas does not follow either.
    readonly property string metrics: [Theme.bodyFont.family, Theme.bodyFont.weight, Theme.bodyPixels, Theme.unitWidth,
                                       Theme.unitHeight].join(" ")
    onMetricsChanged: canvas.requestPaint()

    // A series' colour, in token order.
    function seriesColor(index: int): color {
        switch (index % 4) {
        case 1:
            return root.scheme.chart2
        case 2:
            return root.scheme.chart3
        case 3:
            return root.scheme.chart4
        default:
            return root.scheme.chart1
        }
    }

    Canvas {
        id: canvas
        objectName: "plot"
        anchors.fill: parent

        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()

        // A series' marker, 5 px across: a circle, a square, a triangle or a diamond, in token order.
        function marker(ctx: var, shape: int, x: real, y: real) {
            const r = 2.5
            ctx.beginPath()
            switch (shape % 4) {
            case 1:
                ctx.rect(x - r, y - r, 2 * r, 2 * r)
                break
            case 2:
                ctx.moveTo(x, y - r)
                ctx.lineTo(x + r, y + r)
                ctx.lineTo(x - r, y + r)
                ctx.closePath()
                break
            case 3:
                ctx.moveTo(x, y - r)
                ctx.lineTo(x + r, y)
                ctx.lineTo(x, y + r)
                ctx.lineTo(x - r, y)
                ctx.closePath()
                break
            default:
                ctx.arc(x, y, r, 0, 2 * Math.PI)
                break
            }
            ctx.fill()
        }

        // An open triangle at the plot's edge, pointing out of it: up for a value above the axis, down for below.
        function clipped(ctx: var, x: real, y: real, up: bool) {
            const r = 4
            ctx.beginPath()
            ctx.moveTo(x, up ? y - r : y + r)
            ctx.lineTo(x + r, up ? y + r : y - r)
            ctx.lineTo(x - r, up ? y + r : y - r)
            ctx.closePath()
            ctx.stroke()
        }

        // `text`, or as much of it as fits `room` with an ellipsis.
        function cut(ctx: var, text: string, room: real): string {
            if (ctx.measureText(text).width <= room)
                return text
            const letters = Array.from(text)
            while (letters.length > 0 && ctx.measureText(letters.join("") + "…").width > room)
                letters.pop()
            return letters.join("") + "…"
        }

        onPaint: {
            const ctx = getContext("2d")
            ctx.reset()
            const data = root.chart
            if (!data || data.series === undefined)
                return
            const unitW = Theme.unitWidth
            const unitH = Theme.unitHeight
            const font = Theme.bodyFont
            // A family Context2D does not know (the platform's "Sans Serif" alias) falls back to the generic one, rather
            // than leaving the canvas on its default font and warning on every paint.
            ctx.font = Math.round(Theme.bodyPixels) + "px \"" + font.family + "\", sans-serif"
            ctx.textBaseline = "middle"

            const xTicks = data.xTicks || []
            const xLines = data.xLines || []
            const bands = data.bands || []
            const byLines = data.ticks.length === 0 && data.lines.length >= 3
            const axisTexts = byLines ? data.lines.map(line => line.label) : data.ticks.map(tick => tick.text)
            let gutter = 0
            for (const text of axisTexts)
                gutter = Math.max(gutter, ctx.measureText(text).width)
            gutter = gutter > 0 ? gutter + unitW : unitW / 2
            let hasXLabels = xTicks.length > 0
            for (const series of data.series)
                for (const point of series.points)
                    hasXLabels = hasXLabels || point.xLabel !== ""
            // The legend's lines: a series starts a new one where its label no longer fits, and a label longer than a
            // whole line is cut with an ellipsis.
            const legendLines = []
            if (data.series.length >= 2) {
                const room = Math.max(0, width - unitW - gutter)
                let used = Infinity
                for (let index = 0; index < data.series.length; ++index) {
                    const text = canvas.cut(ctx, data.series[index].label, room - 3 - unitW)
                    const wide = 3 + unitW + ctx.measureText(text).width
                    if (used + wide > room) {
                        legendLines.push([])
                        used = 0
                    }
                    legendLines[legendLines.length - 1].push({"index": index, "text": text, "x": used})
                    used += wide + unitW
                }
            }
            const top = (data.yLabel !== "" ? unitH : 0) + unitH / 2
            const bottom = height - (hasXLabels ? unitH : 0) - legendLines.length * unitH - unitH / 2
            const left = gutter
            const right = width - unitW
            if (right <= left || bottom <= top)
                return
            const ySpan = data.yMax - data.yMin
            const xSpan = data.xMax - data.xMin
            const py = v => top + (ySpan > 0 ? (data.yMax - v) / ySpan : 0.5) * (bottom - top)
            const px = v => left + (xSpan > 0 ? (v - data.xMin) / xSpan : 0.5) * (right - left)
            // A 1 px line on a pixel row's centre, so it is one row and not a blend of two.
            const crisp = v => Math.round(v - 0.5) + 0.5

            if (data.yLabel !== "") {
                ctx.fillStyle = root.scheme.muted
                ctx.textAlign = "left"
                ctx.fillText(data.yLabel, 0, unitH / 2)
            }

            // The ticks, in the gutter.
            ctx.textAlign = "right"
            if (!byLines) {
                ctx.fillStyle = root.scheme.muted
                for (const tick of data.ticks)
                    ctx.fillText(tick.text, left - unitW / 2, py(tick.value))
            }

            // The bands, under everything: a translucent fill in the tone's colour, a 1 px edge at each end, and the
            // label inside the band at the plot's left.
            for (const band of bands) {
                const upper = py(band.to)
                const lower = py(band.from)
                const colour = root.toneOf(band.tone)
                ctx.globalAlpha = 0.15
                ctx.fillStyle = colour
                ctx.fillRect(left, upper, right - left, lower - upper)
                ctx.globalAlpha = 1
                ctx.strokeStyle = colour
                ctx.lineWidth = 1
                ctx.beginPath()
                ctx.moveTo(left, crisp(upper))
                ctx.lineTo(right, crisp(upper))
                ctx.moveTo(left, crisp(lower))
                ctx.lineTo(right, crisp(lower))
                ctx.stroke()
                if (band.label !== "") {
                    ctx.fillStyle = colour
                    ctx.textAlign = "left"
                    ctx.fillText(band.label, left + unitW / 2, upper + unitH / 2)
                }
            }

            // The bars, tallest first: of two bars sharing room the one whose tip is
            // nearer the baseline is drawn over the other, the later series over the earlier on a tie. Stacked bars
            // are each a whole group wide, from their base to their value, in series order. A histogram's bin is a bar
            // from its `x` to its `xTo`, inset half a pixel each side so two bins that touch are told apart.
            const stacked = data.stacked === true
            const barSeries = []
            for (let index = 0; index < data.series.length; ++index)
                if (data.series[index].style === 1)
                    barSeries.push(index)
            const baseline = Math.min(Math.max(0, data.yMin), data.yMax)
            const across = stacked ? 1 : barSeries.length
            const groupWidth = Math.max(across, 0.8 * data.barSlot * (right - left) / xSpan)
            const barWidth = groupWidth / Math.max(1, across)
            // A bar's centre and its tip's side: up for a value above the baseline or beyond the upper end.
            const barCentre = (index, point) => stacked ? px(point.x)
                : px(point.x) - groupWidth / 2 + (barSeries.indexOf(index) + 0.5) * barWidth
            const barUp = point => point.clip === 2 || (point.clip === 0 && point.y >= (point.base !== undefined
                ? point.base : baseline))
            const bars = []
            for (let index = 0; index < data.series.length; ++index) {
                const style = data.series[index].style
                if (style !== 1 && style !== 2)
                    continue
                for (const point of data.series[index].points) {
                    if (point.gap)
                        continue
                    const tip = py(point.y)
                    const from = py(point.base !== undefined ? point.base : baseline)
                    const bin = style === 2
                    bars.push({
                        x: bin ? px(point.x) + 0.5 : barCentre(index, point) - barWidth / 2,
                        width: bin ? Math.max(1, px(point.xTo) - px(point.x) - 1) : barWidth,
                        top: Math.min(tip, from),
                        height: Math.abs(tip - from),
                        colour: point.tone >= 0 ? root.toneOf(point.tone) : root.seriesColor(index)
                    })
                }
            }
            if (!stacked)
                bars.sort((a, b) => b.height - a.height)
            for (const bar of bars) {
                ctx.fillStyle = bar.colour
                ctx.fillRect(bar.x, bar.top, bar.width, bar.height)
            }

            // The boxes, with the bars: each as wide as a group of bars, filled at 15 % opacity and outlined 1 px
            // from `q1` to `q3`, its median a 2 px line across it, its whiskers a 1 px line from the box to `low` and
            // to `high`, each ending in a cap half the box wide.
            for (let index = 0; index < data.series.length; ++index) {
                if (data.series[index].style !== 3)
                    continue
                for (const point of data.series[index].points) {
                    if (point.gap || point.box === undefined)
                        continue
                    const colour = point.tone >= 0 ? root.toneOf(point.tone) : root.seriesColor(index)
                    const centre = px(point.x)
                    const half = groupWidth / 2
                    const upper = py(point.box.q3)
                    const lower = py(point.box.q1)
                    ctx.globalAlpha = 0.15
                    ctx.fillStyle = colour
                    ctx.fillRect(centre - half, upper, groupWidth, lower - upper)
                    ctx.globalAlpha = 1
                    ctx.strokeStyle = colour
                    ctx.lineWidth = 1
                    // On pixel centres, so each edge is one row or column of device pixels.
                    ctx.strokeRect(crisp(centre - half), crisp(upper), Math.round(groupWidth), Math.round(lower - upper))
                    ctx.beginPath()
                    ctx.moveTo(crisp(centre), py(point.box.high))
                    ctx.lineTo(crisp(centre), upper)
                    ctx.moveTo(crisp(centre), lower)
                    ctx.lineTo(crisp(centre), py(point.box.low))
                    ctx.moveTo(centre - half / 2, crisp(py(point.box.high)))
                    ctx.lineTo(centre + half / 2, crisp(py(point.box.high)))
                    ctx.moveTo(centre - half / 2, crisp(py(point.box.low)))
                    ctx.lineTo(centre + half / 2, crisp(py(point.box.low)))
                    ctx.stroke()
                    // Two pixels on a pixel boundary, so the median is two whole rows.
                    ctx.lineWidth = 2
                    ctx.beginPath()
                    ctx.moveTo(centre - half, Math.round(py(point.y)))
                    ctx.lineTo(centre + half, Math.round(py(point.y)))
                    ctx.stroke()
                }
            }

            // The reference lines, then their labels: in the gutter when they label the axis, else at their right end.
            ctx.lineWidth = 1
            for (const line of data.lines) {
                const y = crisp(py(line.value))
                ctx.strokeStyle = root.toneOf(line.tone)
                ctx.setLineDash(line.style === 1 ? [4, 3] : line.style === 2 ? [2, 3] : [])
                ctx.beginPath()
                ctx.moveTo(left, y)
                ctx.lineTo(right, y)
                ctx.stroke()
                ctx.fillStyle = root.toneOf(line.tone)
                if (byLines) {
                    ctx.textAlign = "right"
                    ctx.fillText(line.label, left - unitW / 2, y)
                } else {
                    ctx.textAlign = "right"
                    ctx.fillText(line.label, right, y - unitH / 2)
                }
            }
            // The vertical lines, each from the plot's top to its bottom, its label beside it at the top: after it, or
            // before it near the right edge.
            for (const line of xLines) {
                const x = crisp(px(line.value))
                ctx.strokeStyle = root.toneOf(line.tone)
                ctx.setLineDash(line.style === 1 ? [4, 3] : line.style === 2 ? [2, 3] : [])
                ctx.beginPath()
                ctx.moveTo(x, top)
                ctx.lineTo(x, bottom)
                ctx.stroke()
                if (line.label !== "") {
                    ctx.fillStyle = root.toneOf(line.tone)
                    const flip = x + unitW / 2 + ctx.measureText(line.label).width > right
                    ctx.textAlign = flip ? "right" : "left"
                    ctx.fillText(line.label, flip ? x - unitW / 2 : x + unitW / 2, top + unitH / 2)
                }
            }
            ctx.setLineDash([])

            // Each series: its line, broken at gaps, then its points.
            for (let index = 0; index < data.series.length; ++index) {
                const series = data.series[index]
                const colour = root.seriesColor(index)
                if (series.style !== 0)
                    continue
                if (series.joined) {
                    ctx.strokeStyle = colour
                    ctx.lineWidth = 1.5
                    let open = false
                    ctx.beginPath()
                    for (const point of series.points) {
                        if (point.gap) {
                            open = false
                            continue
                        }
                        if (open)
                            ctx.lineTo(px(point.x), py(point.y))
                        else
                            ctx.moveTo(px(point.x), py(point.y))
                        open = true
                    }
                    ctx.stroke()
                }
                ctx.fillStyle = colour
                for (const point of series.points) {
                    if (!point.gap && point.clip === 0 && point.tone < 0)
                        marker(ctx, index, px(point.x), py(point.y))
                }
            }

            // Clipped and marked points over every series, with their notes.
            for (let index = 0; index < data.series.length; ++index) {
                for (const point of data.series[index].points) {
                    if (point.gap)
                        continue
                    const style = data.series[index].style
                    const isBar = style === 1 || style === 2
                    const isStacked = point.base !== undefined
                    let x = isBar ? barCentre(index, point) : px(point.x)
                    // A bar's cross and note sit half a unit beyond its tip; its triangle is on the axis end. A stacked
                    // bar's cross is at its middle, a bin's over its middle, a box's on its median or, clipped, at the
                    // end its whisker reaches.
                    let y = py(point.y) + (isBar && !isStacked && point.clip === 0 ? (barUp(point) ? -unitH / 2
                        : unitH / 2) : 0)
                    if (style === 2)
                        x = px((point.x + point.xTo) / 2)
                    if (isStacked && point.clip === 0)
                        y = (py(point.base) + py(point.y)) / 2
                    if (style === 3 && point.box !== undefined && point.clip !== 0)
                        y = py(point.clip === 2 ? point.box.high : point.box.low)
                    const colour = point.tone >= 0 ? root.toneOf(point.tone) : root.seriesColor(index)
                    if (point.clip !== 0) {
                        ctx.strokeStyle = colour
                        ctx.lineWidth = 1.5
                        clipped(ctx, x, y, point.clip === 2)
                    } else if (point.tone >= 0) {
                        ctx.strokeStyle = colour
                        ctx.lineWidth = 2
                        ctx.beginPath()
                        ctx.moveTo(x - 5, y - 5)
                        ctx.lineTo(x + 5, y + 5)
                        ctx.moveTo(x + 5, y - 5)
                        ctx.lineTo(x - 5, y + 5)
                        ctx.stroke()
                    }
                    if (point.note !== "") {
                        ctx.fillStyle = colour
                        const wide = ctx.measureText(point.note).width
                        const flip = x + unitW + wide > width
                        ctx.textAlign = flip ? "right" : "left"
                        ctx.fillText(point.note, flip ? x - unitW : x + unitW, y)
                    }
                }
            }

            // The horizontal axis's ticks and the points' labels below the plot, left to right; one that would overlap
            // the last drawn is skipped, and the rightmost is always drawn.
            if (hasXLabels) {
                ctx.fillStyle = root.scheme.muted
                ctx.textAlign = "center"
                const labels = []
                for (const tick of xTicks)
                    labels.push({
                        x: px(tick.value),
                        text: tick.text,
                        half: ctx.measureText(tick.text).width / 2 + unitW / 2
                    })
                for (const series of data.series)
                    for (const point of series.points)
                        if (point.xLabel !== "")
                            labels.push({
                                x: px(point.xTo !== undefined ? (point.x + point.xTo) / 2 : point.x),
                                text: point.xLabel,
                                half: ctx.measureText(point.xLabel).width / 2 + unitW / 2
                            })
                // A label at either end stands inside the canvas, whose edge would cut it.
                for (const label of labels) {
                    const half = label.half - unitW / 2
                    label.x = Math.max(half, Math.min(label.x, width - half))
                }
                labels.sort((a, b) => a.x - b.x)
                const newest = labels[labels.length - 1]
                const y = bottom + unitH
                let reach = -Infinity
                for (let index = 0; index < labels.length - 1; ++index) {
                    const label = labels[index]
                    if (label.x - label.half < reach || label.x + label.half > newest.x - newest.half)
                        continue
                    ctx.fillText(label.text, label.x, y)
                    reach = label.x + label.half
                }
                ctx.fillText(newest.text, newest.x, y)
            }

            // The legend: each series' shape beside its label.
            for (let row = 0; row < legendLines.length; ++row) {
                const y = height - unitH / 2 - (legendLines.length - 1 - row) * unitH
                ctx.textAlign = "left"
                for (const entry of legendLines[row]) {
                    const x = left + entry.x
                    ctx.fillStyle = root.seriesColor(entry.index)
                    const style = data.series[entry.index].style
                    if (style === 1 || style === 2) {
                        ctx.fillRect(x, y - 0.4 * unitH, unitW, 0.8 * unitH)
                    } else if (style === 3) {
                        ctx.strokeStyle = root.seriesColor(entry.index)
                        ctx.lineWidth = 1
                        ctx.strokeRect(x + 0.5, y - 0.4 * unitH, unitW - 1, 0.8 * unitH)
                    } else
                        marker(ctx, entry.index, x + 3, y)
                    ctx.fillStyle = root.scheme.text
                    ctx.fillText(entry.text, x + 3 + unitW, y)
                }
            }
        }
    }
}
