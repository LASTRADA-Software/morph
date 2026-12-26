// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The root of every MorphUi component: what every widget kind shares. The C++ widget writes these properties and
// hears the user through `host`, its relay. The sizing, the bounds and the other properties a container reads from the
// widgets in it are MorphItem's, declared in C++ (module_types.hpp).
MorphItem {
    id: root

    // The relay user actions are reported through: `host.fire(event, payload)` and `host.ask(question, payload)`.
    property var host: null
    // Where the widget sits across its container's axis: its own `alignSelf` (−1 none), else the container's
    // `crossAlign` (0 stretch, 1 start, 2 center, 3 end); `alignAcross` says which way the container places it (0 not
    // at all, 1 horizontally in a column, 2 vertically in a row or grid). The container writes the last two.
    property int crossAlign: 0
    property int alignAcross: 0
    readonly property int placedAlign: alignSelf >= 0 ? alignSelf : crossAlign
    // Whether the keyboard focus is on the accessible proxy of an action drawn as a link in this widget's runs.
    property bool linkFocused: false
    // Whether the widget's sides lie at its container's edges, past the container's horizontal padding: the container
    // gives that padding as `childBleedInset`, and a layout honours the negative margins it becomes.
    property bool bleed: false
    readonly property real bleedInset: bleedInsetOf(root.parent)
    // The `childBleedInset` of a container, 0 for a parent that gives none. The parent is passed as a `var` because
    // only some containers declare the property, and a typed `Item` lookup of it does not lint.
    function bleedInsetOf(holder: var): real {
        const inset = holder ? holder["childBleedInset"] : undefined
        return inset !== undefined ? inset : 0
    }
    // The width this widget's content cannot be narrower than, in pixels; -1 for none. A container binds it to its
    // padding and its content's minimum, so an ancestor sees content that does not fit. A document's `minWidth` wins.
    property real contentMinimumWidth: -1
    // False for a widget whose container places it at a width of its own choosing (a table's cell, at its column's),
    // which must not be pushed wider by its content.
    property bool honoursContentMinimum: true
    // The table that sizes its column by this widget when it is a cell, and the column; the table's cell reports
    // through them (`reportCell`) whenever the widget's widths change.
    property var measuredBy: null
    property int measuredIndex: -1
    function reportMeasure() {
        if (root.measuredBy && root.visible)
            root.measuredBy.reportCell(root.measuredIndex, root)
    }
    onShrinkWidthChanged: root.reportMeasure()
    onWidthFreeNaturalChanged: root.reportMeasure()
    // Whether a content-sized dimension fills the container: the container sets them, from its kind and axis.
    property bool fillsWidth: false
    property bool fillsHeight: false
    // Whether the widget is round: its corners are half its height, and so are its surface's.
    property bool round: false
    // Whether the widget is a square button for a glyph: the theme's corners, at least as wide as tall.
    property bool square: false
    property string tooltip: ""
    // Whether C++ listens for the pointer coming to rest here.
    property bool hoverWatched: false
    property string a11yName: ""
    property int a11yRole: 0
    // What assistive technology reads when the document names no name or role: a kind's own text and role.
    property string defaultName: ""
    property int defaultRole: Accessible.Client
    readonly property string accessibleName: a11yName !== "" ? a11yName : defaultName
    readonly property int accessibleRole: a11yRole !== 0 ? a11yRole : defaultRole
    // The item that is the widget's one accessible node when the root is not: an input's control, which carries
    // the name, the role, the test id and the text or value a driver types into or sets. The control binds
    // `accessibleName` and `accessibleRole` itself, and the root then presents no node of its own.
    property Item accessibleItem: null
    property string surface: ""
    // The radius of a frame the widget draws over its own surface, or -1 when it draws none. The surface's fill
    // takes it, so the fill does not show outside the frame's rounded corners.
    property real frameRadius: -1
    // The corner radius of the surface's background.
    readonly property real surfaceRadius: round ? height / 2 : frameRadius >= 0 ? frameRadius
                                          : surface === "card" ? Theme.radiusCard : 0
    // The colour roles this widget draws with: its own surface's scheme when it has a surface, else the one its
    // container passed down when it adopted it (the theme's at the roots).
    property MorphScheme inheritedScheme: Theme.themeScheme
    readonly property MorphScheme scheme: surface !== "" ? Theme.scheme(surface) : inheritedScheme
    // A drag key as text (`i:<int64>` or `s:<text>`); empty when the widget cannot be dragged.
    property string dragKey: ""
    property bool dropEnabled: false
    // Where the pointer over the widget would drop, "before", "after" or "into"; C++ decides.
    property string dropPosition: "into"
    // The axis of the stack the widget is an entry of, which its stack sets: 1 along a row, else 0 (vertical).
    property int listAxis: 0
    // How deep the widget is in a tree, which its tree writes: -1 outside one. A widget in a tree is indented by its
    // depth and clears its row's disclosure mark.
    property int treeDepth: -1
    // The item keyboard focus goes to.
    property Item focusTarget: root

    // A text role's colour in this widget's scheme: Normal, Muted, Heading, Error, Success, Section, Mono, Overline, Caption, Label, Headline.
    function textColorOf(role: int): color {
        switch (role) {
        case 1:
        case 5:
        case 9:
        case 10:
            return root.scheme.muted
        case 3:
            return root.scheme.error
        case 4:
            return root.scheme.success
        default:
            return root.scheme.text
        }
    }

    // A tone's colour in this widget's scheme: Neutral, Info, Ok, Warn, Err.
    function toneOf(index: int): color {
        switch (index) {
        case 1:
            return root.scheme.info
        case 2:
            return root.scheme.success
        case 3:
            return root.scheme.warn
        case 4:
            return root.scheme.error
        default:
            return root.scheme.neutral
        }
    }

    // A colour as a CSS hex colour, which rich text reads: `#rrggbb`.
    function cssColor(value: color): string {
        const hex = channel => ("0" + Math.round(channel * 255).toString(16)).slice(-2)
        return "#" + hex(value.r) + hex(value.g) + hex(value.b)
    }

    // The rich text of a list of runs, each `{text, strong, mono, tone}` with its text already escaped, in one
    // `pre-wrap` span so line feeds and runs of spaces stay as a plain text keeps them. A strong run is drawn at the
    // theme's strong weight, a mono run in the theme's mono families and a toned run in its tone's colour in this
    // widget's scheme. It reads the theme and the scheme when it is evaluated, so a binding to it follows both.
    // The face a run is drawn in inside text of @p base, which is drawn in @p families: a strong run at the strong
    // weight, a mono run in the mono families, each at @p base's size, as `runsHtml` draws them. It lets a run be
    // measured as it is drawn.
    function runFontOf(base: font, families: list<string>, strong: bool, mono: bool): font {
        const spec = {
            family: mono ? (Theme.monoFamilies.length > 0 ? Theme.monoFamilies[0] : "monospace") : base.family,
            families: mono ? (Theme.monoFamilies.length > 0 ? Array.from(Theme.monoFamilies) : ["monospace"])
                           : (families.length > 0 ? Array.from(families) : [base.family]),
            weight: strong ? Theme.textWeightOf(Theme.strongWeight) : base.weight,
            italic: base.italic,
            capitalization: base.capitalization,
            letterSpacing: base.letterSpacing
        }
        if (base.pixelSize > 0)
            spec.pixelSize = base.pixelSize
        else
            spec.pointSize = base.pointSize
        return Qt.font(spec)
    }
    // A run's text as its characters: the runs carry it escaped for rich text.
    function plainOf(escaped: string): string {
        return escaped.replace(/&lt;/g, "<").replace(/&gt;/g, ">").replace(/&quot;/g, "\"").replace(/&amp;/g, "&")
    }
    function escapedOf(plain: string): string {
        return plain.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;").replace(/"/g, "&quot;")
    }
    function runsHtml(runs: var): string {
        const quoted = Array.from(Theme.monoFamilies).map(family => "'" + family.replace(/\\/g, "\\\\").replace(/'/g, "\\'") + "'")
        const monoFamily = (quoted.length > 0 ? quoted.join(",") : "monospace")
            .replace(/&/g, "&amp;").replace(/"/g, "&quot;").replace(/</g, "&lt;").replace(/>/g, "&gt;")
        let html = "<span style=\"white-space:pre-wrap\">"
        for (const run of runs) {
            let style = ""
            if (run.strong) {
                style += "font-weight:" + Theme.textWeightOf(Theme.strongWeight) + ";"
            }
            if (run.mono) {
                style += "font-family:" + monoFamily + ";"
            }
            if (run.tone !== 0) {
                style += "color:" + root.cssColor(root.toneOf(run.tone)) + ";"
            }
            const markup = style === "" ? run.text : "<span style=\"" + style + "\">" + run.text + "</span>"
            // The banner's action: a link the label's `linkActivated` fires, in the accent and underlined. While the
            // accessible proxy has the focus, its markup is drawn on the focus colour so a keyboard user sees where
            // the focus is. The inner span sets the colour because an anchor takes the style's link colour otherwise.
            const linkStyle = "color:" + root.cssColor(root.linkFocused ? root.scheme.surface : root.scheme.accent)
                + ";text-decoration:underline;"
                + (root.linkFocused ? "background-color:" + root.cssColor(root.scheme.focus) + ";" : "")
            html += run.action
                ? "<a href=\"action\"><span style=\"" + linkStyle + "\">" + run.text + "</span></a>"
                : markup
        }
        return html + "</span>"
    }

    // A tone's fill in this widget's scheme: `color.<tone>.bg`.
    function toneBgOf(index: int): color {
        switch (index) {
        case 1:
            return root.scheme.infoBg
        case 2:
            return root.scheme.successBg
        case 3:
            return root.scheme.warnBg
        case 4:
            return root.scheme.errorBg
        default:
            return root.scheme.neutralBg
        }
    }

    // A tone's outline in this widget's scheme: `color.<tone>.border`.
    function toneBorderOf(index: int): color {
        switch (index) {
        case 1:
            return root.scheme.infoBorder
        case 2:
            return root.scheme.successBorder
        case 3:
            return root.scheme.warnBorder
        case 4:
            return root.scheme.errorBorder
        default:
            return root.scheme.neutralBorder
        }
    }

    // A tone's marker colour in this widget's scheme: `color.<tone>.dot`.
    function toneDotOf(index: int): color {
        switch (index) {
        case 1:
            return root.scheme.infoDot
        case 2:
            return root.scheme.successDot
        case 3:
            return root.scheme.warnDot
        case 4:
            return root.scheme.errorDot
        default:
            return root.scheme.neutralDot
        }
    }

    function fire(event: string, payload: var) {
        if (root.host)
            root.host.fire(event, payload)
    }

    function question(name: string, payload: var): bool {
        return root.host ? root.host.ask(name, payload) : false
    }

    // Whether a key press carries no modifier but the keypad's: a control's own Enter or Space is the plain key, so a
    // chord with modifiers reaches the ancestor that declares it.
    function plainKey(event: var): bool {
        return (event.modifiers & ~Qt.KeypadModifier) === Qt.NoModifier
    }

    // Runs the chord a key is, when this widget declares it; returns whether it did. A control calls it before its
    // own handling of a key, so a chord declared on the very node takes that key from the control.
    function takeOwnChord(event: var): bool {
        return root.chords.length > 0 && root.question("chord", [event.key, event.modifiers])
    }

    // Runs the chord a key is when this widget declares it, called from C++: a spotlight hands its card's keys to the
    // card's widgets before the focused control's own handling.
    function takeChord(key: int, modifiers: int): bool {
        return root.chords.length > 0 && root.question("chord", [key, modifiers])
    }

    // Runs the chord a key is when an ancestor widget declares it, the nearest first; returns whether one did. A text
    // field calls it for Tab, which Qt's text input takes for itself before the key reaches an ancestor's handler.
    function takeAncestorChord(event: var): bool {
        for (let item = root.parent; item; item = item.parent) {
            const widget = item as MorphItem
            if (widget && widget.chords.length > 0 && root.ownChordOf(widget, event))
                return true
        }
        return false
    }
    // Runs the chord of an ancestor when it is one the shell reserves, Ctrl+W or Ctrl+K: a text control asks before its
    // own handling, since some platforms edit text with them.
    function takeReservedChord(event: var): bool {
        return (event.modifiers & ~Qt.KeypadModifier) === Qt.ControlModifier
               && (event.key === Qt.Key_W || event.key === Qt.Key_K) && root.takeAncestorChord(event)
    }
    // The chords a control that reads its keys itself asks for first: the widget's own for any key, and an ancestor's for
    // Tab, which Qt takes to move the focus, and for a key with Ctrl, Alt or Meta, which the control would act on without
    // looking at the modifier. Returns whether one ran.
    function takeControlChord(event: var): bool {
        if (root.takeOwnChord(event))
            return true
        const held = event.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier)
        return (event.key === Qt.Key_Tab || event.key === Qt.Key_Backtab || held !== Qt.NoModifier)
               && root.takeAncestorChord(event)
    }

    // A control's Return or Enter: the widget's own chord first, then `press` for the plain key; one with modifiers goes
    // on to the ancestors' chords.
    function enterPresses(event: var, press: var) {
        if (root.takeOwnChord(event)) {
            event.accepted = true
        } else if (root.plainKey(event)) {
            event.accepted = true
            press()
        } else {
            event.accepted = false
        }
    }

    // Has a text control draw its placeholder as the characters it holds: the style's own label reads markup, and a
    // placeholder is a document's text. Called once the control is made.
    function plainPlaceholder(control: Item) {
        for (const child of control.children) {
            if ("textFormat" in child)
                child["textFormat"] = Text.PlainText
        }
    }

    // Runs @p widget's own chord for @p event. Untyped: `takeOwnChord` is MorphWidget's, and a check against a type
    // declared in QML fails for an object of an engine other than the newest (module_types.hpp).
    function ownChordOf(widget: var, event: var): bool {
        return widget.takeOwnChord(event)
    }

    // A content child under an alignment other than stretch keeps its own extent across; a stretch child keeps its
    // fill, and its maximum with the alignment places it.
    readonly property bool takesShare: parent !== null && ((parent.parent as MorphItem)?.sharesWidth ?? false)
    Layout.fillWidth: takesShare || widthKind === 2 ||
                      (widthKind === 0 && fillsWidth && fillsAcross && !(alignAcross === 1 && placedAlign !== 0))
    Layout.fillHeight: heightKind === 2 || (heightKind === 0 && fillsHeight && !(alignAcross === 2 && placedAlign !== 0))
    Layout.alignment: {
        if (alignAcross === 0 || placedAlign === 0)
            return 0
        if (alignAcross === 1)
            return placedAlign === 1 ? Qt.AlignLeft : placedAlign === 2 ? Qt.AlignHCenter : Qt.AlignRight
        return placedAlign === 1 ? Qt.AlignTop : placedAlign === 2 ? Qt.AlignVCenter : Qt.AlignBottom
    }
    Layout.horizontalStretchFactor: widthKind === 2 ? widthAmount : -1
    Layout.verticalStretchFactor: heightKind === 2 ? heightAmount : -1
    // The width inside a stack's padding, or -1 for a parent that is not a stack. The parameter is untyped because only a
    // stack declares `insetX`.
    function roomOf(stack): real {
        return stack.insetX !== undefined ? stack.width - 2 * stack.insetX : -1
    }
    // A percent width is a share of the stack two levels up (the stack, its layout, this widget), read by its width and
    // padding, never of the layout between them: in a row packed at its natural length the layout's width is its own
    // implicit width, which includes this share.
    readonly property real shareWidth: {
        const stack = parent ? parent.parent : null
        const room = stack ? root.roomOf(stack) : -1
        return widthKind === 3 && room >= 0 ? widthAmount / 100 * room : -1
    }
    // A percent child is not squeezed below its share by a wide sibling: its minimum is the share (held to its maximum).
    // A share of a whole is left to give way, or a row of it beside anything else would grow without end, each width
    // asking for the whole of the one before.
    readonly property real shareFloor: {
        if (widthKind !== 3 || widthAmount >= 100 || shareWidth < 0)
            return -1
        return maxWidthUnits >= 0 ? Math.min(shareWidth, maxWidthUnits * Theme.unitWidth) : shareWidth
    }
    // The least width without a share: the document's `minWidth`, else the content's minimum where it is honoured.
    baseMinimumWidth: minWidthUnits >= 0 ? minWidthUnits * Theme.unitWidth
                                                               : honoursContentMinimum ? contentMinimumWidth : -1
    // The length the stack this widget is in gives it along its row (`stretchWidth`) or column (`stretchHeight`) while it
    // stretches there, else -1. The stack shares its room among the stretching children by weight, so each one's
    // preferred length is its share. The parameter is untyped because only a stack declares `shareOf`.
    function shareIn(stack, along: int): real {
        return stack && stack.shareOf !== undefined ? stack.shareOf(root, along) : -1
    }
    // The share comes from the layout the widget is in when that is a share column (a container's content), else from
    // the stack two levels up.
    function sharerOf(): var {
        return parent && root.dealsShares(parent) ? parent : parent ? parent.parent : null
    }
    // The parameter is untyped because only a share column declares `shareOf`.
    function dealsShares(layout): bool {
        return layout.shareOf !== undefined
    }
    readonly property real stretchWidth: shareIn(sharerOf(), 1)
    readonly property real stretchHeight: shareIn(sharerOf(), 0)
    Layout.preferredWidth: widthKind === 1 ? widthAmount * Theme.unitWidth
                                           : widthKind === 3 ? shareWidth : stretchWidth
    Layout.preferredHeight: heightKind === 1 ? heightAmount * Theme.unitHeight : stretchHeight
    Layout.minimumWidth: Math.max(baseMinimumWidth, shareFloor)
    Layout.maximumWidth: maxWidthUnits >= 0 ? maxWidthUnits * Theme.unitWidth : -1
    Layout.minimumHeight: minHeightUnits >= 0 ? minHeightUnits * Theme.unitHeight : -1
    Layout.maximumHeight: maxHeightUnits >= 0 ? maxHeightUnits * Theme.unitHeight : -1
    // A pane of a splitter is held within the bounds the document gives it, a drag included.
    SplitView.minimumWidth: minWidthUnits >= 0 ? minWidthUnits * Theme.unitWidth : 0
    SplitView.maximumWidth: maxWidthUnits >= 0 ? maxWidthUnits * Theme.unitWidth : Infinity
    SplitView.minimumHeight: minHeightUnits >= 0 ? minHeightUnits * Theme.unitHeight : 0
    SplitView.maximumHeight: maxHeightUnits >= 0 ? maxHeightUnits * Theme.unitHeight : Infinity
    Layout.columnSpan: columnSpan
    Layout.leftMargin: (bleed ? -bleedInset : 0) + (treeDepth >= 0 ? treeDepth * Theme.spaceOf(3) + 2 * Theme.unitWidth : 0)
    Layout.rightMargin: bleed ? -bleedInset : 0

    Accessible.name: accessibleName
    Accessible.role: accessibleRole
    Accessible.ignored: accessibleItem !== null

    // The tooltip, made the first time the widget has one: the attached ToolTip's content item reads markup, and a
    // tooltip is a document's text.
    property ToolTip tip: null
    // What the tooltip says: the node's own `tooltip`, unless a kind has something to say when it has none.
    property string tooltipText: tooltip
    onTooltipTextChanged: {
        if (root.tooltipText !== "" && root.tip === null)
            root.tip = tipComponent.createObject(root) as ToolTip
    }

    Component {
        id: tipComponent

        ToolTip {
            id: tipPopup
            objectName: "tooltip"
            text: root.tooltipText
            visible: root.tooltipText !== "" && hover.hovered
            delay: 600
            contentItem: Text {
                text: tipPopup.text
                textFormat: Text.PlainText
                font: tipPopup.font
                wrapMode: Text.Wrap
                color: tipPopup.palette.toolTipText
            }
        }
    }

    // What a container's content needs across its width and the width it has inside its padding, both in pixels; a
    // container that checks binds them, and the others leave `needWidth` at -1.
    property real needWidth: -1
    property real haveWidth: 0
    // The kind the report names the container by: `row`, `column`, `panel` or `table`.
    property string overflowKind: ""
    // Whether the container has reported its overflow; it reports once while it is mounted.
    property bool overflowReported: false
    // Whether the content is wider than the container by 2 px or more: layouts round each child's width, so a
    // smaller shortfall is not one anybody sees.
    readonly property bool overflowing: needWidth > 0 && needWidth >= haveWidth + 2

    // The name of the child the report singles out, or empty; a container that can name one declares its own.
    function overflowChild(): string {
        return ""
    }

    // Where the container is, as the report names it: its test id, else the nearest ancestor that has one.
    function whereAmI(): string {
        if (root.objectName !== "")
            return root.overflowKind + " `" + root.objectName + "`"
        for (let up = root.parent as Item; up; up = up.parent) {
            if ((up as MorphItem) && up.objectName !== "")
                return "a " + root.overflowKind + " inside `" + up.objectName + "`"
        }
        return "a " + root.overflowKind
    }

    // Whether the content is wider than the container, and the container is shown, sized and in a window: a hidden tab
    // page, a folded section, a closed overlay and a start-up before the window has its size are not.
    readonly property bool overflowCheckable: root.overflowing && root.visible && root.width > 0 &&
                                              root.Window.window !== null

    // Reports the overflow once. It is checked again after the layout has settled, since the width and the content's
    // minimum settle over several passes.
    function checkOverflow() {
        if (root.overflowReported || !root.overflowCheckable)
            return
        root.overflowReported = true
        root.fire("overflow", {
            "where": root.whereAmI(),
            "need": Math.ceil(root.needWidth),
            "have": Math.floor(root.haveWidth),
            "child": root.overflowChild(),
            "table": root.overflowKind === "table"
        })
    }

    // The check waits for the layout to settle: a window resize polishes the items after the events already queued, so
    // a check posted at once would read the widths the old size left. The timer is made the first time a container
    // overflows, so a widget that never does carries none.
    property Timer overflowTimer: null
    Component {
        id: overflowTimerComponent

        Timer {
            interval: 60
            onTriggered: root.checkOverflow()
        }
    }

    onOverflowCheckableChanged: {
        if (root.overflowCheckable) {
            if (root.overflowTimer === null)
                root.overflowTimer = overflowTimerComponent.createObject(root) as Timer
            root.overflowTimer.restart()
        } else if (root.overflowTimer !== null) {
            root.overflowTimer.stop()
        }
    }

    // A widget the user cannot see keeps no keyboard focus, so it takes no keys.
    onVisibleChanged: {
        if (visible)
            return
        const focused = root.Window.activeFocusItem
        for (let at = focused; at; at = at.parent) {
            if (at === root) {
                focused.focus = false
                return
            }
        }
    }

    // The keys a kind takes itself, after the widget's own chords: answers whether it took the key. A kind that takes
    // keys declares its own `ownKey`, which replaces this one; a widget takes none.
    function ownKey(event: var): bool {
        return false
    }

    Keys.onPressed: event => {
        if (root.takeOwnChord(event) || root.ownKey(event))
            event.accepted = true
    }

    HoverHandler {
        id: hover
        onHoveredChanged: {
            if (hovered && root.hoverWatched)
                root.question("hover", [])
        }
    }

    MorphReleaseDrag {
        id: dragHandler
        enabled: root.draggable
        target: root.dragProxy
        onDropped: {
            if (root.dragProxy !== null)
                root.dragProxy.Drag.drop()
        }
        onEndingChanged: {
            // Let go or taken away, the proxy goes back; without a drop, that is all.
            if (dragHandler.ending || dragHandler.active || root.dragProxy === null)
                return
            root.dragProxy.Drag.cancel()
            root.dragProxy.x = 0
            root.dragProxy.y = 0
        }
    }

    // What moves under the pointer while the widget is dragged, carrying the key; the widget itself stays in place.
    component DragSource: Item {
        property string dragKey: ""
    }

    // Where a pointer at (x, y) over the widget drops: C++ splits the widget along the list's axis (`ui::dropPositionAt`)
    // and says whether each position is the one.
    function positionAt(x: real, y: real): string {
        const along = root.listAxis === 1
        const extent = along ? root.width : root.height
        const fraction = extent > 0 ? (along ? x : y) / extent : 0.5
        for (const name of ["before", "after"]) {
            if (root.question("dropPositionIs", [name, fraction]))
                return name
        }
        return "into"
    }

    // The key a drag from a widget carries, or empty. Untyped, because a check against a type declared in QML, this
    // file's DragSource among them, fails for an object of an engine other than the newest (module_types.hpp).
    function keyOf(source: var): string {
        const key = source?.dragKey
        return typeof key === "string" ? key : ""
    }

    // The items below serve a drag, a drop or a surface. Most widgets never have one and every widget would carry them
    // all, so each is made the first time its widget needs it, and kept.
    property Item dragProxy: null
    readonly property bool draggable: root.dragKey !== ""
    onDraggableChanged: {
        if (root.draggable && root.dragProxy === null)
            root.dragProxy = dragProxyComponent.createObject(root) as Item
    }
    Component {
        id: dragProxyComponent

        DragSource {
            id: proxy
            dragKey: root.dragKey
            width: 1
            height: 1
            // Held until the grab is given up, so a drop still has a drag to end.
            Drag.active: dragHandler.active || dragHandler.ending
            Drag.keys: ["morph-key"]
            Drag.source: proxy
        }
    }

    property DropArea dropArea: null
    onDropEnabledChanged: {
        if (root.dropEnabled && root.dropArea === null) {
            root.dropArea = dropAreaComponent.createObject(root) as DropArea
            dropMarksComponent.createObject(root)
        }
    }
    Component {
        id: dropAreaComponent

        // Below the widgets inside this one, so a drop over one of them that takes drops is that one's.
        DropArea {
            z: -1
            anchors.fill: parent
            enabled: root.dropEnabled
            keys: ["morph-key"]
            onEntered: drag => {
                const key = root.keyOf(drag.source)
                drag.accepted = (key === "" || key !== root.dragKey) && root.question("accepts", key)
                root.dropPosition = root.positionAt(drag.x, drag.y)
            }
            onPositionChanged: drag => {
                root.dropPosition = root.positionAt(drag.x, drag.y)
            }
            onDropped: drop => {
                const key = root.keyOf(drop.source)
                // A widget dropped on itself moves nothing.
                if (key !== "" && key === root.dragKey)
                    return
                if (root.question("accepts", key)) {
                    drop.accept()
                    root.fire("drop", [key, root.positionAt(drop.x, drop.y)])
                }
            }
        }
    }
    Component {
        id: dropMarksComponent

        // Where a drop would land, over everything the widget shows.
        Item {
            id: marks
            readonly property bool over: root.dropArea !== null && root.dropArea.containsDrag
            anchors.fill: parent
            z: 100

            Rectangle {
                anchors.fill: parent
                visible: marks.over && root.dropPosition === "into"
                color: "transparent"
                border.color: root.scheme.info
                border.width: 2
            }

            // The insertion line of a drop in front of or behind the widget, across its list's axis.
            Rectangle {
                objectName: "dropLine"
                readonly property bool along: root.listAxis === 1
                readonly property bool leading: root.dropPosition === "before"
                visible: marks.over && root.dropPosition !== "into"
                color: root.scheme.info
                x: along && !leading ? parent.width - width : 0
                y: !along && !leading ? parent.height - height : 0
                width: along ? 2 : parent.width
                height: along ? parent.height : 2
            }
        }
    }

    // A surface's background, under everything the widget shows; a card has the card's radius and a shadow below it.
    property Item surfaceItem: null
    property Item surfaceShadow: null
    readonly property bool hasSurface: root.surface !== ""
    readonly property bool isCard: root.surface === "card"
    onHasSurfaceChanged: {
        if (root.hasSurface && root.surfaceItem === null)
            root.surfaceItem = surfaceComponent.createObject(root) as Item
    }
    onIsCardChanged: {
        if (root.isCard && root.surfaceShadow === null)
            root.surfaceShadow = surfaceShadowComponent.createObject(root) as Item
    }
    Component {
        id: surfaceComponent

        // A kind draws what stands on the surface above -1: the surface may be made after it.
        Rectangle {
            anchors.fill: parent
            z: -1
            visible: root.hasSurface && Theme.draws(root.surface)
            radius: root.surfaceRadius
            color: root.scheme.surface
            border.width: root.surface === "toolbar" || root.isCard ? 1 : 0
            border.color: root.scheme.border
        }
    }
    Component {
        id: surfaceShadowComponent

        Rectangle {
            anchors.fill: parent
            anchors.leftMargin: Theme.cardShadowOffsetX - Theme.cardShadowSpread
            anchors.rightMargin: -Theme.cardShadowOffsetX - Theme.cardShadowSpread
            anchors.topMargin: Theme.cardShadowOffsetY - Theme.cardShadowSpread
            anchors.bottomMargin: -Theme.cardShadowOffsetY - Theme.cardShadowSpread
            z: -2
            visible: root.isCard
            radius: Theme.radiusCard + Theme.cardShadowBlur / 4
            color: Theme.cardShadowColor
        }
    }
}
