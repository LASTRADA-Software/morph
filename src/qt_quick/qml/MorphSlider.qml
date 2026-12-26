// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls

// An integer slider, with the text that stands for its value after the track when it has one. A move reports the
// rounded value; a read-only slider takes focus and refuses every move.
MorphField {
    id: root

    // The value C++ last showed, which a refused move returns to.
    property real shownValue: 0
    // Whether the value moved during the press that is still down, so its release commits.
    property bool movedWhilePressed: false
    // What the value means, drawn after the track and announced first in the description; empty for none. Qt Quick
    // gives a slider's accessible node a numeric value only, so the text cannot stand in its place.
    property string valueText: ""
    readonly property Item valueLabel: valueLabelItem
    // The room the text takes, its gap included: the widest text shown so far, so the track does not change its length
    // under the pointer each time a move makes the text a little shorter; at most half the control.
    property real widestText: 0
    readonly property real textRoom: valueText === "" ? 0 : Math.min(widestText + Theme.spaceOf(1), controlWidth / 2)

    function show(value: real) {
        root.shownValue = value
        slider.value = value
    }

    // A value set on the control itself, as assistive technology sets it, is a move and its commit: `moved` is only for
    // the pointer, the wheel and the keys. Asked once the change is over, when a move has put its value in `shownValue`.
    function settleValue() {
        const shown = Math.max(slider.from, Math.min(slider.to, root.shownValue))
        if (slider.pressed || Math.round(slider.value) === Math.round(shown))
            return
        if (root.readOnly) {
            slider.value = root.shownValue
            return
        }
        root.shownValue = Math.round(slider.value)
        root.fire("change", root.shownValue)
        root.fire("commit", root.shownValue)
    }

    control: slider
    accessibleItem: slider
    defaultRole: Accessible.Slider
    announcedPrefix: valueText

    Label {
        id: valueLabelItem
        objectName: "valueText"
        textFormat: Text.PlainText
        font: Theme.bodyFont
        x: root.controlWidth - width
        y: slider.y + (slider.height - height) / 2
        width: Math.max(0, root.textRoom - Theme.spaceOf(1))
        visible: root.valueText !== ""
        text: root.valueText
        color: root.scheme.text
        horizontalAlignment: Text.AlignRight
        elide: Text.ElideRight
        // The slider's own description says it.
        Accessible.ignored: true
    }

    // The text's own width: the label elides, so its implicit width follows the room it is given.
    TextMetrics {
        font: Theme.bodyFont
        text: root.valueText
        onAdvanceWidthChanged: root.widestText = Math.max(root.widestText, Math.ceil(advanceWidth))
    }

    Slider {
        id: slider
        width: root.controlWidth - root.textRoom
        // The style's handle, with its border in the field's tone while it has one.
        handle: Rectangle {
            objectName: "handle"
            x: slider.leftPadding + (slider.horizontal ? slider.visualPosition * (slider.availableWidth - width)
                                                       : (slider.availableWidth - width) / 2)
            y: slider.topPadding + (slider.horizontal ? (slider.availableHeight - height) / 2
                                                      : slider.visualPosition * (slider.availableHeight - height))
            implicitWidth: 28
            implicitHeight: 28
            radius: width / 2
            color: slider.pressed ? slider.palette.light : slider.palette.window
            border.width: slider.visualFocus ? 2 : 1
            border.color: root.shownTone !== 0 ? root.toneOf(root.shownTone)
                                               : slider.activeFocus ? slider.palette.highlight : slider.palette.mid
        }
        // The widget's own chords come before the control's handling of the key.
        Keys.priority: Keys.BeforeItem
        Keys.onPressed: event => event.accepted = root.takeControlChord(event)
        // Declared, as the text input's field declares them.
        Accessible.role: root.accessibleRole
        Accessible.name: root.accessibleName
        Accessible.description: root.accessibleDescription
        onMoved: {
            if (root.readOnly) {
                value = root.shownValue
                return
            }
            root.shownValue = Math.round(value)
            root.fire("change", root.shownValue)
            if (slider.pressed) {
                root.movedWhilePressed = true
            } else {
                root.fire("commit", root.shownValue)
            }
        }
        onValueChanged: Qt.callLater(root.settleValue)
        onPressedChanged: {
            if (!pressed && root.movedWhilePressed) {
                root.movedWhilePressed = false
                root.fire("commit", root.shownValue)
            }
        }
    }
}
