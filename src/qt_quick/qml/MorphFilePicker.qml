// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts

// A file path with a button that opens the platform's file dialog, to open an existing file or to save one.
MorphField {
    id: root

    property bool save: false
    property string path: ""
    // Whether a page's own file input stands in for the dialog: on WebAssembly the dialog browses a file system of the
    // page's, so the picker asks C++ for the browser's chooser first and falls back to the dialog without one. A
    // picker that saves keeps the dialog.
    property bool browserPicker: Qt.platform.os === "wasm"

    // Opens the chooser: the browser's where there is one, else the platform's file dialog.
    function browse() {
        if (root.readOnly)
            return
        if (root.browserPicker && !root.save && root.question("browserPick", null))
            return
        dialog.open()
    }

    // Reports a path as the dialog would.
    function pick(chosen: string) {
        if (root.readOnly)
            return
        root.fire("picked", chosen)
    }

    control: row
    accessibleItem: pathField
    focusTarget: root.readOnly ? pathField : browse
    defaultRole: Accessible.EditableText

    RowLayout {
        id: row
        width: root.controlWidth

        // The path is the widget's node, declared as the text input's field declares it; the button beside it
        // is a node of its own.
        TextField {
            font: Theme.controlFontOf(Font.Normal)
            id: pathField
            Layout.fillWidth: true
            color: root.scheme.text
            placeholderTextColor: root.scheme.placeholderText
            leftPadding: Theme.spaceOf(3)
            rightPadding: Theme.spaceOf(3)
            background: MorphInputBackground {
                tone: root.shownTone
                scheme: root.scheme
                focused: pathField.activeFocus
                readOnly: root.readOnly
            }
            readOnly: true
            text: root.path
            Accessible.role: root.accessibleRole
            Accessible.name: root.accessibleName
            Accessible.description: root.accessibleDescription
        }

        Button {
            font: Theme.controlFontOf(Font.Normal)
            id: browse
            text: root.save ? qsTr("Save as…") : qsTr("Browse…")
            palette.buttonText: root.scheme.text
            background: MorphButtonBackground {
                scheme: root.scheme
                hovered: browse.hovered
                pressed: browse.down
                focused: browse.visualFocus
            }
            Accessible.role: Accessible.Button
            Accessible.name: text
            enabled: !root.readOnly
            onClicked: root.browse()
            Keys.priority: Keys.BeforeItem
            Keys.onPressed: event => event.accepted = root.takeControlChord(event)
            Keys.onReturnPressed: event => root.enterPresses(event, () => root.browse())
            Keys.onEnterPressed: event => root.enterPresses(event, () => root.browse())
        }
    }

    FileDialog {
        id: dialog
        fileMode: root.save ? FileDialog.SaveFile : FileDialog.OpenFile
        onAccepted: root.pick(selectedFile.toString())
    }
}
