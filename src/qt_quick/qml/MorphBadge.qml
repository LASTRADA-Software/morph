// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls

// A short label in a tone, with an optional icon, drawn as a tag: a small strong label on the tone's fill, with
// square-ish corners and no border. Outlined, it is drawn on the surface's fill with a border in the tone's outline
// colour. Quiet, it is outlined in the control border with the muted text colour, whatever the tone. A removable badge
// is a chip, a control's label rather than a status: the control surface and border, the body font, and a remove
// button after the text, which takes the focus; a click on it, or Delete, Backspace, Enter
// or Space while it has the focus, removes the badge.
MorphWidget {
    id: root

    fillsAcross: false

    property int tone: 0
    property string text: ""
    property string icon: ""
    // Outlined: the surface's fill, with the tone's outline colour as border and its colour as text; set once.
    property bool outline: false
    // Quiet: an outlined badge in the control border and the muted text colour, whatever the tone; set once.
    property bool quiet: false
    // Whether the badge has a remove button, and the button's accessible name; set by C++ before the first frame.
    property bool removable: false
    property string removeLabel: ""
    // Whether the label is drawn in the mono face; set once. `round` is the widget's.
    property bool mono: false
    // Whether the label is cut with an ellipsis where the badge is narrower than its content; a table sets it on a
    // cell it places at a width of its own. A badge elsewhere is never narrower than its natural width.
    property bool elideToWidth: false
    // A neutral outline or chip takes the text colour and the control border; a toned one, the tone's colours.
    readonly property bool plain: root.tone === 0 && (root.outline || root.removable)
    readonly property bool framed: root.outline || root.removable
    readonly property color outlineColor: root.tone === 0 || root.quiet ? root.scheme.controlBorder
                                                                        : root.toneBorderOf(root.tone)

    focusTarget: root.removable && root.removeButton !== null ? root.removeButton : root

    // The remove button and the dashed outline are made the first time the badge is removable or outlined in dashes:
    // most badges are neither.
    property Item removeButton: null
    property Item dashedOutline: null
    readonly property bool dashed: root.framed && root.scheme.borderDashed
    function makeParts() {
        if (root.removeButton === null && root.removable)
            root.removeButton = removeComponent.createObject(content) as Item
        if (root.dashedOutline === null && root.dashed)
            root.dashedOutline = dashedComponent.createObject(fill) as Item
    }
    onRemovableChanged: root.makeParts()
    onDashedChanged: root.makeParts()
    Component.onCompleted: root.makeParts()

    function removeIt() {
        root.fire("remove", undefined)
    }

    // The icon's URL in the theme's set; without one, the icon's name is drawn before the text, as text.
    readonly property string iconSource: Theme.iconSourceIn(root.icon, root.plain ? root.scheme.text
                                                                                    : root.toneOf(root.tone))

    // A tag insets its label 1 px above and below and one and a half spacing units at each side. A chip is the
    // control height less 6 px, with a spacing step of 2 before the label and its remove button against the end.
    readonly property real chipHeight: Theme.targetHeight - 6
    // The side padding in all, and the width of what the row holds around the label. Both are read from the parts, not
    // from the row's own implicit width, which sums the label as it is drawn and so would follow an elided width.
    readonly property real sidePadding: root.removable ? Theme.spaceOf(2) : Theme.spaceOf(1) * 3
    readonly property real iconRoom: root.iconSource !== "" ? label.implicitHeight + Theme.spaceOf(1) : 0
    readonly property real removeRoom: root.removable ? root.chipHeight - 2 + Theme.spaceOf(1) : 0
    readonly property real naturalWidth: root.sidePadding + root.iconRoom + label.implicitWidth + root.removeRoom
    contentMinimumWidth: root.naturalWidth
    // The full text is the tooltip while the label is cut, unless the node gives its own.
    tooltipText: root.tooltip !== "" ? root.tooltip : label.truncated ? root.text : ""
    // A round badge is at least as wide as it is tall: a circle for a short label, a stadium for a longer one.
    implicitWidth: root.round ? Math.max(root.naturalWidth, implicitHeight) : root.naturalWidth
    implicitHeight: root.removable ? root.chipHeight : label.implicitHeight + 2

    Rectangle {
        id: fill
        objectName: "fill"
        anchors.fill: parent
        radius: root.round ? height / 2 : Theme.radiusBadge
        color: root.removable ? root.scheme.controlSurface
                              : root.outline ? root.scheme.surface : root.toneBgOf(root.tone)
        border.width: root.framed && !root.scheme.borderDashed ? 1 : 0
        border.color: root.outlineColor
    }

    Component {
        id: dashedComponent

        MorphDashedOutline {
            objectName: "dashedOutline"
            visible: root.dashed
            color: root.outlineColor
            radius: fill.radius
        }
    }

    Row {
        id: content
        clip: root.elideToWidth
        x: root.removable ? Theme.spaceOf(2) : root.round ? (root.width - width) / 2 : Theme.spaceOf(1) * 1.5
        anchors.verticalCenter: parent.verticalCenter
        spacing: Theme.spaceOf(1)

        Image {
            objectName: "icon"
            visible: root.iconSource !== ""
            source: root.iconSource
            sourceSize.height: label.implicitHeight
            height: label.implicitHeight
            width: visible ? height : 0
            anchors.verticalCenter: parent.verticalCenter
        }

        Label {
            textFormat: Text.PlainText
            id: label
            objectName: "label"
            font: root.removable ? Theme.bodyFont
                                 : root.mono ? Theme.monoFontOf(Theme.smallPixels, Theme.strongWeight)
                                             : Theme.smallStrongFont
            text: (root.icon !== "" && root.iconSource === "" ? root.icon + " " : "") + root.text
            elide: root.elideToWidth ? Text.ElideRight : Text.ElideNone
            width: root.elideToWidth ? Math.max(0, Math.min(label.implicitWidth, root.width - root.sidePadding -
                                                                                      root.iconRoom - root.removeRoom))
                                     : label.implicitWidth
            color: root.quiet ? root.scheme.muted : root.plain ? root.scheme.text : root.toneOf(root.tone)
            anchors.verticalCenter: parent.verticalCenter
        }
    }

    Component {
        id: removeComponent

        ToolButton {
            objectName: "remove"
            visible: root.removable
            focusPolicy: Qt.StrongFocus
            padding: 0
            height: root.chipHeight - 2
            width: visible ? height : 0
            anchors.verticalCenter: parent.verticalCenter
            icon.source: Theme.iconSource("close")
            icon.color: "transparent"
            text: icon.source.toString() !== "" ? "" : "×"
            font: Theme.bodyFont
            palette.buttonText: root.scheme.muted
            Accessible.name: root.removeLabel
            Accessible.role: Accessible.Button
            onClicked: root.removeIt()
            Keys.priority: Keys.BeforeItem
            Keys.onPressed: event => {
                event.accepted = false
                if (root.takeOwnChord(event)) {
                    event.accepted = true
                    return
                }
                if (!root.plainKey(event)) {
                    event.accepted = false
                    return
                }
                if (event.key === Qt.Key_Delete || event.key === Qt.Key_Backspace || event.key === Qt.Key_Return
                        || event.key === Qt.Key_Enter) {
                    event.accepted = true
                    root.removeIt()
                }
            }
        }
    }
}
