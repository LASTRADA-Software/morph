// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A colour: a preview square, a hex field and a row of swatches. C++ reads the typed text (`#rrggbb` or `rrggbb`),
// shows the colour it names in lower case and reports it; text that is not a colour stays in the field with a message
// under it and reports nothing. A swatch reports its colour at once.
MorphField {
    id: root

    // The colour shown, `#rrggbb`, or empty for none: the preview's fill.
    property string value: ""
    // The preset colours, each `{color, label}`.
    property var swatches: []
    // The message under the hex field while its text is not a colour; empty shows none.
    property string refusal: ""
    // Whether the user edited the text since it was last committed.
    property bool edited: false
    // The hex field, which C++ writes the text of.
    readonly property Item hexField: field

    // Shows a colour in the hex field and the preview.
    function show(text: string): void {
        field.text = text
        root.value = text
        root.refusal = ""
        root.edited = false
    }

    // A swatch's name: its label, else its colour.
    function swatchName(swatch: var): string {
        return swatch.label !== "" ? swatch.label : swatch.color
    }

    function pickSwatch(color: string): void {
        if (root.readOnly)
            return
        root.fire("pick", color)
    }

    control: body
    accessibleItem: field
    defaultRole: Accessible.EditableText
    // The refusal reads with the field's description.
    announcedUnit: refusal

    ColumnLayout {
        id: body
        width: root.controlWidth
        spacing: Theme.spaceOf(1)

        RowLayout {
            Layout.fillWidth: true
            spacing: Theme.spaceOf(2)

            Rectangle {
                id: preview
                objectName: "preview"
                Layout.preferredWidth: field.implicitHeight
                Layout.preferredHeight: field.implicitHeight
                radius: Theme.spaceOf(1)
                color: root.value !== "" ? root.value : "transparent"
                border.width: 1
                border.color: root.scheme.controlBorder
                Accessible.ignored: true
            }

            TextField {
                font: Theme.controlFontOf(Font.Normal)
                id: field
                Layout.fillWidth: true
                // The widget's own chords come before the control's handling of the key.
                Keys.priority: Keys.BeforeItem
                Keys.onPressed: event => event.accepted = root.takeOwnChord(event)
                color: root.scheme.text
                placeholderText: "#rrggbb"
                placeholderTextColor: root.scheme.placeholderText
                leftPadding: Theme.inputPaddingX
                rightPadding: Theme.inputPaddingX
                background: MorphInputBackground {
                    tone: root.refusal !== "" ? 4 : root.shownTone
                    scheme: root.scheme
                    focused: field.activeFocus
                    readOnly: root.readOnly
                }
                readOnly: root.readOnly
                Accessible.role: root.accessibleRole
                Accessible.name: root.accessibleName
                Accessible.description: root.accessibleDescription
                onTextEdited: root.edited = true
                onEditingFinished: {
                    if (!root.edited || root.readOnly)
                        return
                    root.edited = false
                    root.fire("edit", text)
                }
            }
        }

        Label {
            textFormat: Text.PlainText
            font: Theme.bodyFont
            id: refusalLabel
            objectName: "refusal"
            Layout.fillWidth: true
            visible: root.refusal !== ""
            text: root.refusal
            color: root.scheme.error
            wrapMode: Text.Wrap
        }

        Flow {
            id: swatchRow
            objectName: "swatches"
            Layout.fillWidth: true
            visible: root.swatches.length > 0
            spacing: Theme.spaceOf(1)

            Repeater {
                model: root.swatches

                Button {
                    id: swatch
                    required property var modelData
                    objectName: "swatch"
                    implicitWidth: field.implicitHeight
                    implicitHeight: field.implicitHeight
                    padding: 0
                    enabled: !root.readOnly
                    focusPolicy: Qt.StrongFocus
                    hoverEnabled: true
                    ToolTip.visible: hovered
                    ToolTip.text: root.swatchName(modelData)
                    background: Rectangle {
                        radius: Theme.spaceOf(1)
                        color: swatch.modelData.color
                        border.width: swatch.visualFocus || swatch.modelData.color === root.value ? 2 : 1
                        border.color: swatch.visualFocus ? root.scheme.focus
                                      : swatch.modelData.color === root.value ? root.scheme.accent
                                                                              : root.scheme.controlBorder
                    }
                    Accessible.role: Accessible.Button
                    Accessible.name: root.swatchName(modelData)
                    onClicked: root.pickSwatch(modelData.color)
                }
            }
        }
    }
}
