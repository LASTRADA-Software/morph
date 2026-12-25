// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls

// The tooltip of the item it fills, made the first time it shows, so an item that is never pointed at has none. Its
// text is drawn as the characters it holds: the attached ToolTip's content item reads markup, and what a tooltip says
// is a document's or a record's text.
Item {
    id: host

    property string text: ""
    property bool shown: false
    property int delay: 0
    property ToolTip tip: null

    anchors.fill: parent
    onShownChanged: host.make()
    Component.onCompleted: host.make()
    function make() {
        if (host.shown && host.tip === null)
            host.tip = tipComponent.createObject(host) as ToolTip
    }

    Component {
        id: tipComponent

        ToolTip {
            id: popup
            objectName: "lazyTip"
            text: host.text
            visible: host.shown && host.text !== ""
            delay: host.delay
            contentItem: Text {
                text: popup.text
                textFormat: Text.PlainText
                font: popup.font
                wrapMode: Text.Wrap
                color: popup.palette.toolTipText
            }
        }
    }
}
