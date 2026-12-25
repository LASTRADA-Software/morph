// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A passive, transient message near a corner of the window: never modal, never dims, never takes focus, and
// dismisses only on its own timer. `show` always restarts the timer and updates the message, whether or not the
// toast is already on-screen, and announces the message to assistive technology: politely, or assertively for an
// error, so a listener hears it without the focus moving. The timer stands still while the pointer is over the
// toast and starts again in full when it leaves, so a message being read is not taken away.
MorphWidget {
    id: root

    implicitWidth: 0
    implicitHeight: 0

    // How long the toast stays up once nothing holds it, in ms.
    property int dismissInterval: 4000

    function show(text: string, tone: int): void {
        popup.text = text
        popup.tone = tone
        popup.open()
        if (!hover.hovered)
            dismissTimer.restart()
        root.announce()
    }

    // The message, as a live region announces it: assertive for an error (tone 4, `Tone::Err`), polite otherwise.
    function announce(): void {
        // `announce` is Qt 6.8's; before it the lookup is undefined and nothing is called.
        // qmllint disable missing-property
        if (popup.text === "" || typeof message.Accessible.announce !== "function")
            return
        message.Accessible.announce(popup.text, popup.tone === 4 ? Accessible.Assertive : Accessible.Polite)
        // qmllint enable missing-property
    }

    Timer {
        id: dismissTimer
        interval: root.dismissInterval
        onTriggered: popup.close()
    }

    Popup {
        id: popup
        property string text: ""
        property int tone: 0

        // Placed in the window's own coordinates, wherever the widget that shows it stands.
        parent: root.Overlay.overlay
        x: (popup.Overlay.overlay?.width ?? 0) - width - Theme.unitWidth
        y: (popup.Overlay.overlay?.height ?? 0) - height - Theme.unitHeight
        modal: false
        dim: false
        focus: false
        closePolicy: Popup.NoAutoClose

        background: Rectangle {
            color: Qt.tint(root.scheme.surface, root.toneBgOf(popup.tone))
            border.color: root.toneBorderOf(popup.tone)
            radius: Theme.radiusCard

            // The pointer over the toast holds it: the timer stops, and starts again in full when the pointer leaves.
            HoverHandler {
                id: hover
                objectName: "toastHover"
                onHoveredChanged: {
                    if (hover.hovered)
                        dismissTimer.stop()
                    else if (popup.opened)
                        dismissTimer.restart()
                }
            }
        }

        contentItem: RowLayout {
            spacing: Theme.spaceOf(2)

            Image {
                objectName: "toneIcon"
                readonly property string name: ["", "tone.info", "tone.ok", "tone.warn", "tone.err"][popup.tone] ?? ""
                visible: source.toString() !== ""
                source: Theme.iconSource(name)
                sourceSize.height: Theme.bodyPixels
                Layout.preferredHeight: Theme.bodyPixels
                Layout.preferredWidth: visible ? Theme.bodyPixels : 0
            }

            Label {
                id: message
                objectName: "toastMessage"
                Accessible.role: Accessible.StaticText
                Accessible.name: popup.text
                textFormat: Text.PlainText
                font: Theme.bodyFont
                text: popup.text
                color: root.scheme.text
                wrapMode: Text.Wrap
                // A longer message wraps inside the window: a gap to its edge at either side, the toast's own padding and
                // the icon taken off.
                Layout.maximumWidth: Math.max(Theme.unitWidth, (popup.Overlay.overlay?.width ?? Infinity)
                                                               - 6 * Theme.unitWidth - Theme.bodyPixels)
            }
        }
    }
}
