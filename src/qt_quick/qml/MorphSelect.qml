// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls

// A choice among labelled options, as a drop-down, as radio buttons, or as one row of joined segments. The keys stay
// in C++: QML sees the labels and reports the index the user chose.
MorphField {
    id: root

    property bool radio: false
    // Every option a segment of one row, the marked one raised; fixed at creation.
    property bool segmented: false
    property list<string> options: []
    // The option shown as chosen, or -1.
    property int marked: -1

    // Whether the drop-down needs the picker: it is searched, chooses several options, or an option has a group or a
    // detail. It stays so once it is.
    property bool rich: false
    // Untyped, because a property typed with a type declared in QML refuses an object of an engine other than the newest
    // (module_types.hpp).
    property var picker: null
    // What the picker shows; see there.
    property string shown: ""
    property var rows: []
    property var places: []
    property int highlightedRow: -1
    property int listed: 0
    property bool searched: false
    property bool multiple: false
    onRichChanged: {
        if (!root.rich || root.picker !== null)
            return
        const focused = combo.activeFocus
        combo.popup.close()
        root.picker = pickerComponent.createObject(root)
        if (focused)
            root.picker.forceActiveFocus()
    }
    function closeList() {
        root.picker?.closeList()
    }

    Component {
        id: pickerComponent

        MorphSelectPicker {
            field: root
            width: root.controlWidth
            shown: root.shown
            rows: root.rows
            places: root.places
            highlightedRow: root.highlightedRow
            listed: root.listed
            searched: root.searched
            multiple: root.multiple
            onOpening: root.fire("opening", 0)
            onOpened: root.fire("open", 0)
            onSearchEdited: text => root.fire("search", text)
            onMoved: (move, shown) => root.fire("move", [move, shown])
            onJumped: text => root.fire("jump", text)
            onPicked: row => {
                if (!root.readOnly)
                    root.fire("pick", row)
            }
        }
    }

    // Whether the drop-down's list is open, and the option highlighted in it.
    readonly property bool listOpen: root.picker !== null ? root.picker.listOpen : combo.popup.visible
    readonly property int highlightedOption: combo.highlightedIndex
    // Moves the open list's highlight to option `index`: new options keep it on the option it was on.
    function highlight(index: int) {
        for (let steps = root.options.length; steps > 0 && combo.highlightedIndex !== index; --steps) {
            const before = combo.highlightedIndex
            if (before < index)
                combo.incrementCurrentIndex()
            else
                combo.decrementCurrentIndex()
            if (combo.highlightedIndex === before)
                return
        }
    }

    // Shows option `index` as chosen, or none for -1.
    function mark(index: int) {
        root.marked = index
        combo.currentIndex = index
        for (let i = 0; i < radioButtons.count; ++i) {
            const button = radioButtons.itemAt(i) as RadioButton
            if (button)
                button.checked = i === index
        }
    }

    function choose(index: int) {
        if (root.readOnly) {
            root.mark(root.marked)
            return
        }
        root.marked = index
        root.fire("select", index)
    }

    control: root.segmented ? segments : root.radio ? radios : root.picker ?? combo
    accessibleItem: control
    // A radio group's focus is on an option: the marked one, else the first.
    focusTarget: root.radio && radioButtons.count > 0 ? radioButtons.itemAt(Math.max(0, root.marked)) ?? radios : control
    // A drop-down the document names no name reads the option it shows; a radio group or a segmented control is a
    // group of its options (Qt has no radio-group role).
    defaultName: root.radio || root.segmented ? "" : root.picker !== null ? root.shown : combo.displayText
    defaultRole: root.radio || root.segmented ? Accessible.Grouping : Accessible.ComboBox

    // Left and Right on a segmented select choose the previous or the next option, and stop at the ends; with none
    // marked, Right chooses the first and Left the last.
    function step(by: int): bool {
        const next = root.marked >= 0 ? root.marked + by : by > 0 ? 0 : root.options.length - 1
        if (next < 0 || next >= root.options.length)
            return root.marked >= 0
        root.choose(next)
        return true
    }

    // The drop-down's keys. The chords come first: the widget's own, and an ancestor's for a letter, which would search
    // the options, and for Return or Enter on a closed list, which else opens it.
    function comboKey(event: var): bool {
        if (root.takeControlChord(event))
            return true
        const enter = event.key === Qt.Key_Return || event.key === Qt.Key_Enter
        if (enter && !combo.popup.visible) {
            if (!root.plainKey(event))
                return false
            if (!root.takeAncestorChord(event))
                combo.popup.open()
            return true
        }
        const held = event.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier)
        if (event.text === "" || event.text < " " || event.text === "\u007f")
            return false
        if (held === Qt.NoModifier)
            return event.key !== Qt.Key_Space && root.takeAncestorChord(event)
        // No search for a letter with a modifier; what is around the field may still take it.
        for (let at = root.parent; at; at = at.parent) {
            if (/** @type {any} */ (at).ownKey?.(event))
                break
        }
        return true
    }

    ComboBox {
        font: Theme.controlFontOf(Font.Normal)
        id: combo
        // An option is a row of the control height less 2 px; the list shows at most `maxRows` of them.
        readonly property real optionHeight: Theme.targetHeight - 2
        readonly property int maxRows: 8
        visible: !root.radio && !root.segmented && root.picker === null
        // The value and the chevron place themselves; the style's own padding would add to their insets.
        padding: 0
        leftPadding: 0
        rightPadding: 0
        // The widget's own chords come before the control's handling of the key.
        Keys.priority: Keys.BeforeItem
        Keys.onPressed: event => event.accepted = root.comboKey(event)
        width: root.controlWidth
        palette.buttonText: root.scheme.text
        palette.text: root.scheme.text
        background: MorphInputBackground {
            tone: root.shownTone
            scheme: root.scheme
            focused: combo.visualFocus || combo.popup.visible
            readOnly: root.readOnly
        }
        // The value starts `input.paddingX` in from the border, and stops short of the chevron.
        contentItem: Text {
            objectName: "value"
            leftPadding: Theme.inputPaddingX
            rightPadding: combo.indicator.width + Theme.inputPaddingX * 2
            text: combo.displayText
            textFormat: Text.PlainText
            font: combo.font
            color: root.scheme.text
            elide: Text.ElideRight
            verticalAlignment: Text.AlignVCenter
        }
        indicator: Image {
            objectName: "indicator"
            x: combo.width - width - Theme.inputPaddingX
            y: (combo.height - height) / 2
            // The select's own icon names first, so a set can draw it apart from a section's chevron; the section
            // chevron's names when the set lacks them.
            readonly property string ownSource: Theme.iconSource(combo.popup.visible ? "select.close" : "select.open")
            readonly property string themedSource: ownSource !== ""
                    ? ownSource : Theme.iconSource(combo.popup.visible ? "nav.collapse" : "nav.expand")
            source: themedSource

            Text {
                textFormat: Text.PlainText
                // The chevron the theme draws as a path when it names none of these icons.
                anchors.centerIn: parent
                visible: parent.themedSource === ""
                text: combo.popup.visible ? "▴" : "▾"
                color: root.scheme.muted
            }
        }
        // The drop-down: under the combo, as wide as it, in the shared popup frame; at most eight rows tall, then it
        // scrolls.
        popup: Popup {
            id: dropdown
            y: combo.height
            width: combo.width
            implicitHeight: Math.min(contentItem.implicitHeight, combo.optionHeight * combo.maxRows) + topPadding +
                            bottomPadding
            padding: Theme.spaceOf(1)
            onAboutToShow: placement.place(dropdown, combo)
            onWidthChanged: {
                if (visible)
                    placement.place(dropdown, combo)
            }

            MorphPopupPlacement {
                id: placement
            }

            contentItem: ListView {
                objectName: "options"
                clip: true
                implicitHeight: contentHeight
                model: combo.popup.visible ? combo.delegateModel : null
                currentIndex: combo.highlightedIndex
            }
            background: MorphPopupBackground {
            }
        }
        model: root.options
        currentIndex: -1
        // The style's delegate draws an option's label as an IconLabel, which reads markup.
        delegate: ItemDelegate {
            id: option
            objectName: "option"
            required property int index
            required property string modelData
            readonly property bool current: combo.currentIndex === index
            width: ListView.view ? ListView.view.width : implicitWidth
            height: combo.optionHeight
            padding: 0
            leftPadding: Theme.spaceOf(2)
            rightPadding: Theme.spaceOf(2)
            text: modelData
            font.family: combo.font.family
            font.pixelSize: combo.font.pixelSize
            // The theme's strong weight, never a literal one: a family without that weight may match another face.
            font.weight: Theme.textWeightOf(option.current ? Theme.strongWeight : Font.Normal)
            highlighted: combo.highlightedIndex === index
            hoverEnabled: combo.hoverEnabled
            palette.text: Theme.cardScheme.text
            contentItem: Item {
                MorphPlainContent {
                    anchors.fill: parent
                    anchors.rightMargin: check.visible ? check.implicitWidth + Theme.spaceOf(2) : 0
                    control: option
                    color: Theme.cardScheme.text
                    alignment: Qt.AlignLeft
                }
                Text {
                    id: check
                    objectName: "check"
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    visible: option.current
                    text: "✓"
                    textFormat: Text.PlainText
                    font: option.font
                    color: Theme.cardScheme.accent
                }
            }
            background: Rectangle {
                objectName: "optionFill"
                radius: Theme.radiusBadge
                color: option.highlighted || option.hovered ? Theme.cardScheme.hover : "transparent"
            }
        }
        // Declared, as the text input's field declares them.
        Accessible.role: root.accessibleRole
        Accessible.name: root.accessibleName
        Accessible.description: root.accessibleDescription
        // A hidden item is still in the accessibility tree: only the presentation shown is the widget's node.
        Accessible.ignored: root.radio || root.segmented || root.picker !== null
        onActivated: index => root.choose(index)

        // Reported also with no options, so a failed fetch of them can be retried when the user asks for them.
        Connections {
            target: combo.popup
            function onOpened() {
                root.fire("open", 0)
            }
        }
    }

    Column {
        id: radios
        visible: root.radio
        // The widget's own chords come before the control's handling of the key.
        Keys.priority: Keys.BeforeItem
        Keys.onPressed: event => event.accepted = root.takeControlChord(event)
        width: root.controlWidth
        Accessible.role: root.accessibleRole
        Accessible.name: root.accessibleName
        Accessible.description: root.accessibleDescription
        Accessible.ignored: !root.radio

        Repeater {
            id: radioButtons
            // The count, not the list: options sent again with new labels keep their buttons, and the focus.
            model: root.options.length

            RadioButton {
                id: radioButton
                font: Theme.bodyFont
                required property int index
                readonly property string modelData: root.options[index] ?? ""
                // No wider than the field: a longer label is cut with an ellipsis.
                width: Math.min(implicitWidth, radios.width)
                text: modelData
                // The style's indicator, with its border in the field's tone while it has one.
                indicator: Rectangle {
                    objectName: "radioIndicator"
                    implicitWidth: 28
                    implicitHeight: 28
                    x: radioButton.leftPadding
                    y: radioButton.topPadding + (radioButton.availableHeight - height) / 2
                    radius: width / 2
                    color: radioButton.down ? root.scheme.hover : root.scheme.controlSurface
                    border.width: radioButton.visualFocus ? 2 : 1
                    border.color: root.shownTone !== 0 ? root.toneOf(root.shownTone)
                                                       : radioButton.visualFocus ? root.scheme.focus : root.scheme.controlBorder

                    Rectangle {
                        x: (parent.width - width) / 2
                        y: (parent.height - height) / 2
                        width: 20
                        height: 20
                        radius: width / 2
                        color: root.scheme.text
                        visible: radioButton.checked
                    }
                }
                contentItem: Text {
                    leftPadding: radioButton.indicator.width + radioButton.spacing
                    text: radioButton.text
                    textFormat: Text.PlainText
                    font: radioButton.font
                    color: root.scheme.text
                    elide: Text.ElideRight
                    verticalAlignment: Text.AlignVCenter
                }
                // Each option is a node of its own, named by its label, that a driver presses.
                Accessible.role: Accessible.RadioButton
                Accessible.name: modelData
                Accessible.ignored: !root.radio
                onClicked: root.choose(index)
            }
        }
    }

    // One Tab stop, entered at the marked option: the segments take no focus of their own.
    Rectangle {
        id: segments
        objectName: "segments"
        visible: root.segmented
        activeFocusOnTab: root.segmented
        width: root.widthKind === 2 ? root.controlWidth : Math.min(implicitWidth, root.controlWidth)
        // From the segments' own widths, which the row does not follow while they are shared out.
        implicitWidth: {
            let wide = 4
            for (let at = 0; at < segmentButtons.count; ++at)
                wide += segmentButtons.itemAt(at)?.implicitWidth ?? 0
            return wide
        }
        // Whether the segments share the track's width: a stretched control's equally, and one narrower than its
        // segments ask for, each in proportion.
        readonly property bool squeezed: width < implicitWidth
        implicitHeight: Theme.touchTargets ? Theme.targetHeight : Theme.targetHeight - 8
        radius: Theme.radiusControl
        color: root.scheme.track
        border.width: root.shownTone !== 0 || activeFocus ? (activeFocus ? 2 : 1) : 0
        border.color: root.shownTone !== 0 ? root.toneOf(root.shownTone) : root.scheme.focus
        Accessible.role: root.accessibleRole
        Accessible.name: root.accessibleName
        // The focus stays on the group as the choice moves, so the group says it.
        Accessible.description: [root.options[root.marked] ?? "", root.accessibleDescription].filter(line => line !== "")
                                                                                             .join("\n")
        Accessible.ignored: !root.segmented
        Keys.onPressed: event => {
            if (root.takeControlChord(event))
                event.accepted = true
            // The keypad flag is not a modifier: macOS sets it on every arrow key.
            else if (event.key === Qt.Key_Left && (event.modifiers & ~Qt.KeypadModifier) === Qt.NoModifier)
                event.accepted = root.step(-1)
            else if (event.key === Qt.Key_Right && (event.modifiers & ~Qt.KeypadModifier) === Qt.NoModifier)
                event.accepted = root.step(1)
        }

        Row {
            id: segmentRow
            x: 2
            y: 2
            height: segments.height - 4

            Repeater {
                id: segmentButtons
                model: root.segmented ? root.options : []

                Button {
                    id: segment
                    objectName: "segment"
                    required property int index
                    required property string modelData
                    readonly property bool marked: index === root.marked
                    focusPolicy: Qt.NoFocus
                    height: segmentRow.height
                    width: root.widthKind === 2 && root.options.length > 0
                           ? (segments.width - 4) / root.options.length
                           : segments.squeezed ? implicitWidth * Math.max(0, segments.width - 4) / (segments.implicitWidth - 4)
                                               : implicitWidth
                    leftPadding: Theme.spaceOf(3)
                    rightPadding: Theme.spaceOf(3)
                    topPadding: 0
                    bottomPadding: 0
                    text: modelData
                    font: Theme.controlFontOf(segment.marked ? Theme.strongWeight : Font.Normal)
                    contentItem: MorphPlainContent {
                        control: segment
                        color: segment.marked ? root.scheme.text : root.scheme.muted
                    }
                    background: Rectangle {
                        radius: Theme.radiusControl - 1
                        color: segment.marked ? root.scheme.surface : "transparent"
                        border.width: segment.marked ? 1 : 0
                        border.color: root.scheme.border
                    }
                    Accessible.role: Accessible.RadioButton
                    Accessible.name: modelData
                    Accessible.checked: marked
                    Accessible.ignored: !root.segmented
                    // The group takes the focus before the choice is reported, so an edit elsewhere is committed first.
                    onClicked: {
                        segments.forceActiveFocus(Qt.MouseFocusReason)
                        root.choose(index)
                    }
                }
            }
        }
    }
}
