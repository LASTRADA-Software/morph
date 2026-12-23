// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts

// What a dialog and a drawer share: a zero-sized placeholder for the modal popup each declares, whose MorphOverlayBody
// reads these properties. Each declares the rest of its restyle API itself (`content`, `footer`, `shown`, `show`,
// `dismiss`), since a restyle must declare every member of the root and the popup and the body are not part of it.
MorphWidget {
    property string title: ""
    // A line under the title, in the head, divided from the body by a rule: the overlay's accessible description.
    property string description: ""
    // The description as runs (`{text, strong, mono, tone}`, each text escaped), which `description` then holds the
    // joined characters of; while there are any, the label shows their markup.
    property var descriptionRuns: []
    // The label of the dismiss control: a sheet's, or the head's `closeButton`.
    property string dismissLabel: "Close"
    // A muted note trailing on the title's row.
    property string headNote: ""
    // A muted note leading in the footer's row.
    property string footerNote: ""
    // Whether the title's row holds a dismiss control.
    property bool closeButton: false
    // Set while C++ opens or closes it, so that is not taken for a dismissal.
    property bool programmatic: false

    defaultName: title
    defaultRole: Accessible.Dialog
    implicitWidth: 0
    implicitHeight: 0
    // The root is only a zero-sized placeholder for the popup, which is reparented to the Overlay; without these,
    // MorphWidget's own Layout.preferredWidth/Height (bound from widthKind/heightKind) would make it claim real space in
    // whatever layout holds the node, though a document's `sizing` means the popup's own width.
    Layout.preferredWidth: -1
    Layout.fillWidth: false
    Layout.preferredHeight: -1
    Layout.fillHeight: false
}
