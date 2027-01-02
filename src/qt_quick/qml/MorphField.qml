// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls

// The root of text and the six inputs: the field state, with the messages shown under the control in the error
// colour, then the description, muted or in the tone's colour, and a stale value dimmed. While `labelShown`, the field's `caption` is drawn above the control; otherwise
// the caption is drawn elsewhere (a form's cell), and a restyle reads `caption` knowing that.
MorphWidget {
    id: root

    property bool readOnly: false
    property bool required: false
    property list<string> errors: []
    property bool stale: false
    // A line that describes the field, shown under the messages.
    property string description: ""
    // An evaluation of the value, as the `Tone` index (0 none): it outlines the control and colours the description.
    property int tone: 0
    // The tone the control is outlined in: `Err` while the field has errors, whatever its own tone, so errors and an
    // evaluation share one outline.
    readonly property int shownTone: shownErrors.length > 0 ? 4 : tone
    // The control the kind shows; the field lays it out above its messages.
    property Item control: null
    // What the field lays out for it: the control itself, or the viewport it scrolls in.
    property Item frame: root.control
    // Whether Escape gave up what was typed: the field commits nothing when what that key runs hides it or takes the
    // focus, which reaches it on a later turn. The user's next key or press while it has the focus, or the focus coming
    // back, makes it an edit again (`keepEdit`); the text stays as it is.
    property bool givenUp: false
    function giveUpEdit(): void {
        root.givenUp = true
    }
    readonly property bool editing: accessibleItem !== null && accessibleItem.activeFocus
    onEditingChanged: root.keepEdit()
    function keepEdit(): void {
        if (root.editing)
            root.givenUp = false
    }
    // The widget's own message about text it refused, shown before the errors; empty for none.
    property string refusal: ""
    readonly property var shownErrors: root.refusal === "" ? root.errors : [root.refusal].concat(root.errors)
    // The field's label, and whether the field draws it as a visible caption above the control.
    property string caption: ""
    // A hint drawn after the caption and its required mark, in the caption's face and led by a middle dot; only while
    // the caption is drawn.
    property string captionHint: ""
    property bool labelShown: false
    // The caption, the required mark, the hint, the messages and the description are each made the first time the
    // field has one, not with every field: most fields show none of them, and an item made and never shown still
    // costs its creation and its bindings. Once made, each stays and hides with its value.
    property Label captionLabel: null
    property Label marker: null
    property Label hintLabel: null
    property Label messages: null
    property Label descriptionLabel: null
    readonly property bool captionDrawn: captionLabel !== null && captionLabel.visible
    readonly property bool messagesShown: messages !== null && messages.visible
    readonly property bool descriptionDrawn: descriptionLabel !== null && descriptionLabel.visible
    readonly property real captionHeight: captionDrawn ? captionLabel.implicitHeight : 0
    readonly property real captionContentWidth: captionLabel !== null ? captionLabel.contentWidth : 0
    readonly property string hintText: "\u00b7 " + root.captionHint
    readonly property bool hintShown: root.captionHint !== "" && root.captionDrawn
    // The required mark follows the caption while one is drawn; a kind whose control is text it lays out itself
    // (`markerFollowsText`) has the mark follow the text's last line, at `textEndX`, `textEndY`; otherwise the mark
    // sits beside the control, at the field's right edge.
    property bool markerFollowsText: false
    property real textEndX: 0
    property real textEndY: 0
    readonly property bool markerAfterCaption: captionHeight > 0
    readonly property real markerWidth: marker !== null ? marker.implicitWidth : 0
    // The room the mark takes on the line it follows: a space step, then the mark.
    readonly property real markerRoom: Theme.spaceOf(1) + markerWidth
    // The room the hint takes after the caption and its mark: the hint's text and a step before it, at most half the
    // field, so a long hint cannot push the caption out.
    readonly property real hintRoom: hintShown ? Math.min(hintMetrics.advanceWidth + Theme.spaceOf(1), root.width / 2) : 0
    readonly property real controlWidth: width - (!required || markerAfterCaption ? 0
                                                  : markerFollowsText ? markerRoom : markerWidth)
    // The unit a kind shows beside its value, announced last, so a listener hears the value with its unit; and the
    // prefix it shows before the value, announced first.
    property string announcedUnit: ""
    property string announcedPrefix: ""
    // What assistive technology reads as the field's description: the prefix, its messages, then its description,
    // then the unit.
    readonly property string accessibleDescription: {
        const lines = Array.from(shownErrors).concat(description === "" ? [] : [description])
                            .concat(announcedUnit === "" ? [] : [announcedUnit])
        return (announcedPrefix === "" ? lines : [announcedPrefix].concat(lines)).join("\n")
    }

    // A required field is the one whose error comes and goes as the user types, so it keeps the room under its
    // control whether or not the error shows: the description's height, or one line of messages, whichever is more.
    // While the error shows it takes the description's place, so what is below the field does not move.
    readonly property real reservedRoom: required ? Math.max(descriptionLabel !== null ? descriptionLabel.implicitHeight
                                                                                      : 0, messageLine.height) : 0
    readonly property bool descriptionShown: root.description !== "" && !(required && shownErrors.length > 0)
    readonly property real messagesY: captionHeight + (frame ? frame.height : 0)
    focusTarget: control ? control : root
    implicitWidth: Math.max(captionDrawn ? captionLabel.implicitWidth + (required ? markerRoom : 0)
                                           + (hintShown ? hintMetrics.advanceWidth + Theme.spaceOf(1) : 0)
                                         : 0,
                            (frame ? frame.implicitWidth : 0) + (!required || markerAfterCaption ? 0
                                                                     : markerFollowsText ? markerRoom
                                                                                         : markerWidth))
    implicitHeight: captionHeight + (frame ? frame.implicitHeight : 0) +
                    (required ? Math.max(reservedRoom, messagesShown ? messages.implicitHeight : 0)
                              : (messagesShown ? messages.implicitHeight : 0) +
                                (descriptionDrawn ? descriptionLabel.implicitHeight : 0))
    opacity: stale ? Theme.staleOpacity : 1.0
    Accessible.description: accessibleDescription

    // Makes each part the field now has and has not made yet. The description is made for a required field too: the
    // room it keeps under the control is sized by it.
    function makeParts() {
        if (root.captionLabel === null && root.caption !== "")
            root.captionLabel = captionComponent.createObject(root) as Label
        if (root.marker === null && root.required)
            root.marker = markerComponent.createObject(root) as Label
        if (root.hintLabel === null && root.captionHint !== "")
            root.hintLabel = hintComponent.createObject(root) as Label
        if (root.messages === null && root.shownErrors.length > 0)
            root.messages = messagesComponent.createObject(root) as Label
        if (root.descriptionLabel === null && (root.description !== "" || root.required))
            root.descriptionLabel = descriptionComponent.createObject(root) as Label
    }
    onCaptionChanged: root.makeParts()
    onRequiredChanged: root.makeParts()
    onCaptionHintChanged: root.makeParts()
    onShownErrorsChanged: root.makeParts()
    onDescriptionChanged: root.makeParts()
    Component.onCompleted: root.makeParts()

    Component {
        id: captionComponent

        Label {
            textFormat: Text.PlainText
            font: Theme.fieldCaptionFont
            objectName: "caption"
            // Elided short of the mark and the hint, so both stay visible after it.
            width: Math.max(0, root.width - (root.required ? root.markerRoom : 0) - root.hintRoom)
            visible: root.labelShown && root.caption !== ""
            text: root.caption
            color: root.scheme.text
            elide: Text.ElideRight
        }
    }

    // The control sits under the caption only while one is drawn, so a kind's own placement stands otherwise.
    Binding {
        target: root.frame
        property: "y"
        value: root.captionHeight
        when: root.frame !== null && root.captionHeight > 0
    }

    Component {
        id: markerComponent

        Label {
            textFormat: Text.PlainText
            font: Theme.bodyFont
            objectName: "requiredMark"
            x: root.markerAfterCaption ? root.captionContentWidth + Theme.spaceOf(1)
                                       : root.markerFollowsText ? Math.min(root.textEndX + Theme.spaceOf(1),
                                                                           root.width - implicitWidth)
                                                                : root.width - implicitWidth
            y: root.markerAfterCaption ? 0 : root.markerFollowsText ? root.textEndY : root.captionHeight
            visible: root.required
            text: "*"
            color: root.scheme.error
        }
    }

    // The hint's own width: its label elides, so its implicit width follows the room it is given.
    TextMetrics {
        id: hintMetrics
        font: Theme.captionFont
        text: root.hintText
    }

    Component {
        id: hintComponent

        Label {
            textFormat: Text.PlainText
            font: Theme.captionFont
            objectName: "captionHint"
            x: root.captionContentWidth + (root.required ? root.markerRoom : 0) + Theme.spaceOf(1)
            width: Math.max(0, root.hintRoom - Theme.spaceOf(1))
            visible: root.hintShown
            text: root.hintText
            color: root.scheme.text
            elide: Text.ElideRight
        }
    }

    // One line of messages, to size the room a required field keeps for them.
    FontMetrics {
        id: messageLine
        font: Theme.bodyFont
    }

    Component {
        id: messagesComponent

        Label {
            objectName: "messages"
            textFormat: Text.PlainText
            font: Theme.bodyFont
            y: root.messagesY
            width: root.width
            visible: root.shownErrors.length > 0
            text: root.shownErrors.join("\n")
            color: root.scheme.error
            wrapMode: Text.Wrap
        }
    }

    Component {
        id: descriptionComponent

        Label {
            objectName: "description"
            textFormat: Text.PlainText
            font: Theme.bodyFont
            y: root.messagesY + (root.required ? root.reservedRoom : root.messagesShown ? root.messages.height : 0)
            width: root.width
            visible: root.descriptionShown
            text: root.description
            color: root.tone !== 0 ? root.toneOf(root.tone) : root.scheme.muted
            wrapMode: Text.Wrap
        }
    }
}
