// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A framed region with a title and `padding` (a spacing step) around its content. A collapsible panel is an accordion section:
// its header button asks to collapse or expand it, and a collapsed panel hides its content.
MorphWidget {
    id: root

    property string title: ""
    // A panel that folds takes the focus on its header, which Enter and Space toggle.
    focusTarget: root.collapsible ? header.toggle : root
    property int padding: 0
    property bool collapsible: false
    property bool collapsed: false
    readonly property Item content: column
    readonly property Item headerArea: header.slot
    // Whether a shown content child stretches down; the content then takes the panel's spare height, else a filler
    // does, which keeps the content under the header instead of centred in the spare height.
    readonly property bool contentStretches: {
        for (const child of column.children) {
            if (child.visible && child.heightKind === 2)
                return true
        }
        return false
    }
    // The scheme the frame and the divider draw with: a panel that names no surface is a card, whatever scheme it
    // inherits.
    readonly property MorphScheme frameScheme: root.surface === "" ? Theme.cardScheme : root.scheme
    // Whether the content is hidden, so the panel is its header row alone.
    readonly property bool folded: root.collapsible && root.collapsed
    readonly property bool headerRowShown: root.title !== "" || root.collapsible || headerArea.children.length > 0
    // Whether the content follows a foldable header: that row is a touch target tall already, so the content starts at
    // its foot, with no padding or spacing between them.
    readonly property bool followsHeader: root.headerRowShown && root.collapsible

    implicitWidth: frame.implicitWidth
    implicitHeight: frame.implicitHeight
    needWidth: inner.Layout.minimumWidth
    haveWidth: inner.width
    contentMinimumWidth: 2 * Theme.spaceOf(root.padding) + 2 + root.needWidth
    overflowKind: "panel"
    // The width the content asks for however wide the panel is laid out, or -1 while none of it has such a width: the
    // widest child or the header, with the padding and the border.
    widthFreeNatural: {
        let given = false
        let widest = header.visible ? header.implicitWidth : 0
        for (const object of column.children) {
            const child = object as MorphItem
            if (!child || !child.visible)
                continue
            const free = child.widthFreeNatural
            given = given || free >= 0
            widest = Math.max(widest, free >= 0 ? free : child.implicitWidth)
        }
        return given ? widest + 2 * Theme.spaceOf(root.padding) + 2 : -1
    }
    frameRadius: Theme.radiusCard

    Rectangle {
        id: frame
        objectName: "frame"
        anchors.fill: parent
        implicitWidth: inner.implicitWidth + 2 * Theme.spaceOf(root.padding) + 2
        implicitHeight: inner.implicitHeight + Theme.spaceOf(root.padding) *
                        (root.folded ? 0 : root.followsHeader ? 1 : 2) + 2
        // A panel that names no surface fills itself as a card. One that names a surface the theme draws leaves the
        // fill to the widget, which draws that surface behind the frame, so the frame is not drawn twice.
        color: root.surface === "" ? Theme.cardScheme.surface
               : Theme.draws(root.surface) ? "transparent" : root.scheme.surface
        radius: Theme.radiusCard
        border.color: root.frameScheme.border

        // A card's shadow, drawn under a panel that names no surface unless it sits on a card already: a card on a
        // card has no elevation.
        Rectangle {
            objectName: "frameShadow"
            anchors.fill: parent
            anchors.leftMargin: Theme.cardShadowOffsetX - Theme.cardShadowSpread
            anchors.rightMargin: -Theme.cardShadowOffsetX - Theme.cardShadowSpread
            anchors.topMargin: Theme.cardShadowOffsetY - Theme.cardShadowSpread
            anchors.bottomMargin: -Theme.cardShadowOffsetY - Theme.cardShadowSpread
            z: -1
            visible: root.surface === "" && root.inheritedScheme !== Theme.cardScheme
            radius: Theme.radiusCard + Theme.cardShadowBlur / 4
            color: Theme.cardShadowColor
        }

        ColumnLayout {
            id: inner
            anchors.fill: parent
            anchors.leftMargin: Theme.spaceOf(root.padding) + 1
            anchors.rightMargin: Theme.spaceOf(root.padding) + 1
            // A foldable panel's header is flush with the frame's top.
            anchors.topMargin: (root.followsHeader ? 0 : Theme.spaceOf(root.padding)) + 1
            // A folded panel is its header row inside the frame: no padding below it and no spacing to the hidden content.
            anchors.bottomMargin: (root.folded ? 0 : Theme.spaceOf(root.padding)) + 1
            spacing: root.folded || root.followsHeader ? 0 : 5  // the layout's default otherwise

            MorphSectionHeader {
                id: header
                owner: root
                visible: root.headerRowShown
                Layout.fillWidth: true
                // A header sits at least one step in from the frame, whatever the padding around the content.
                Layout.leftMargin: Math.max(0, Theme.spaceOf(2) - Theme.spaceOf(root.padding))
                Layout.rightMargin: Layout.leftMargin
                title: root.title
                open: !root.collapsed
                foldable: root.collapsible
                scheme: root.frameScheme
                onToggled: {
                    root.collapsed = !root.collapsed
                    root.fire("toggle", root.collapsed)
                }
            }

            MorphShareColumn {
                id: column
                // What a bleeding child reaches past: the panel's padding, so it ends at the frame's inner edges.
                readonly property real childBleedInset: Theme.spaceOf(root.padding)
                visible: !root.collapsible || !root.collapsed
                Layout.fillWidth: true
                Layout.fillHeight: root.contentStretches
            }

            Item {
                Layout.fillHeight: true
                visible: !root.contentStretches && !root.folded
            }
        }
    }
}
