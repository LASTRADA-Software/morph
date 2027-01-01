// SPDX-License-Identifier: Apache-2.0
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls

// A date, or a date and a time, typed in the display zone in the application's pattern, or as `yyyy-MM-dd` or
// `yyyy-MM-dd HH:mm` without one. C++ formats and parses it; an edit is reported once the user finishes it, and an
// empty field is a cleared value. A day chosen in the calendar beside the field is written by C++ too, in the same
// pattern, so the field's text is the one source of the value.
MorphField {
    id: root

    property bool withTime: false
    property bool edited: false
    // The display zone, minutes from UTC: the calendar's today is the zone's, not the system's.
    property int offsetMinutes: 0
    // The pattern the field shows and reads its value in; empty is ISO. Set again when the session's pattern changes.
    property string pattern: ""
    // The field's day as C++ last read it, `{year, month (zero-based), day}`, or null when it names none.
    property var chosen: null

    control: field
    accessibleItem: field
    defaultRole: Accessible.EditableText

    // The month the calendar shows, zero-based as `MonthGrid` takes it.
    property int pickerMonth: 0
    // English whatever the desktop's language: both frontends write the session's text, not the system's.
    readonly property var monthNames: ["January", "February", "March", "April", "May", "June", "July", "August",
                                       "September", "October", "November", "December"]
    property int pickerYear: 0

    // The field's date, which the calendar opens on and marks.
    readonly property var chosenDate: root.chosen

    // The zone's today, from UTC fields so the system time zone never moves it.
    function today(): var {
        const now = new Date(Date.now() + root.offsetMinutes * 60000)
        return {
            year: now.getUTCFullYear(),
            month: now.getUTCMonth(),
            day: now.getUTCDate()
        }
    }

    // The zone's day the calendar rings, taken as it opens: a clock is nothing a binding follows.
    property var ringed: null

    // Reports the typed text once; C++ says whether it refused it (`refusal`).
    function commitEdit() {
        if (!root.edited || root.givenUp)
            return
        root.edited = false
        root.fire("edit", field.text)
    }
    // What was typed before the field became read-only is reported as it does, or the field would go on showing a
    // value it has not.
    onReadOnlyChanged: {
        if (root.readOnly)
            root.commitEdit()
    }
    // Return or Enter reports the text; it goes on to the ancestors' chords unless the text was refused.
    function enterPressed(event: var) {
        if (root.takeOwnChord(event))
            return
        const typed = root.edited
        root.commitEdit()
        event.accepted = typed && root.refusal !== ""
    }

    // A field the user cannot edit keeps no calendar open.
    readonly property bool editable: root.visible && root.enabled && !root.readOnly
    onEditableChanged: {
        if (!root.editable)
            picker.close()
    }

    // Opens the calendar on the date in the field, a typed one included.
    function openPicker(): void {
        root.commitEdit()
        const chosen = root.chosenDate
        const today = root.today()
        root.ringed = today
        root.pickerYear = chosen !== null ? chosen.year : today.year
        root.pickerMonth = chosen !== null ? chosen.month : today.month
        picker.open()
    }

    function stepMonth(by: int): void {
        const month = root.pickerMonth + by
        if (month < 0) {
            root.pickerMonth = 11
            root.pickerYear -= 1
        } else if (month > 11) {
            root.pickerMonth = 0
            root.pickerYear += 1
        } else {
            root.pickerMonth = month
        }
    }

    // C++ writes the day, with the time of day already in the field, in the field's pattern, and reports it.
    function pickDay(year: int, month: int, day: int): void {
        if (!root.editable)
            return
        // The pick reports its own change: a later blur must not report it again.
        root.edited = false
        // Closed first, which gives the field the focus: what the report focuses then keeps it.
        picker.close()
        root.fire("pick", [year, month, day])
    }

    // The colour of the text: the scheme's.
    readonly property color textColor: root.scheme.text
    // While the text is cut, its whole is the tooltip, unless the node gives its own.
    tooltipText: root.tooltip !== "" ? root.tooltip : elision.shown && elision.truncated ? field.text : ""

    TextField {
        font: Theme.controlFontOf(Font.Normal)
        id: field
        width: root.controlWidth
        // A field not being edited shows its text from the start; while it has the focus it follows the cursor.
        autoScroll: field.activeFocus
        // The widget's own chords come before the control's handling of the key.
        Keys.priority: Keys.BeforeItem
        Keys.onPressed: event => event.accepted = root.takeControlChord(event)
        Keys.onReturnPressed: event => root.enterPressed(event)
        Keys.onEnterPressed: event => root.enterPressed(event)
        // The elided copy draws the text in its place while it shows.
        color: elision.shown ? "transparent" : root.textColor
        placeholderTextColor: root.scheme.placeholderText
        leftPadding: Theme.inputPaddingX
        // The text stops before the calendar button.
        rightPadding: Theme.inputPaddingX + (pickerButton.visible ? pickerButton.implicitWidth : 0)
        background: MorphInputBackground {
            tone: root.shownTone
            scheme: root.scheme
            focused: field.activeFocus
            readOnly: root.readOnly
        }
        readOnly: root.readOnly
        placeholderText: root.pattern !== "" ? root.pattern.toLowerCase().replace("xxx", "+hh:mm")
                                             : root.withTime ? "yyyy-mm-dd hh:mm" : "yyyy-mm-dd"
        // Declared, as the text input's field declares them.
        Accessible.role: root.accessibleRole
        Accessible.name: root.accessibleName
        Accessible.description: root.accessibleDescription
        onTextEdited: {
            root.edited = true
            root.givenUp = false
            root.refusal = ""
        }
        onEditingFinished: root.commitEdit()

        MorphFieldElision {
            id: elision
            editor: field
            textColor: root.textColor
        }

        ToolButton {
            id: pickerButton
            objectName: "datePickerButton"
            anchors.right: parent.right
            // Inside the field's one-pixel border, not over it.
            anchors.rightMargin: 1
            anchors.verticalCenter: parent.verticalCenter
            height: parent.height - 2
            width: height
            focusPolicy: Qt.NoFocus
            visible: !root.readOnly
            Accessible.name: "Pick a date"
            icon.source: Theme.iconSource("date.pick")
            icon.color: "transparent"
            text: icon.source.toString() !== "" ? "" : "▦"
            palette.buttonText: root.scheme.muted
            // A click on the button of an open calendar closes it.
            onClicked: {
                if (picker.visible)
                    picker.close()
                else
                    root.openPicker()
            }
        }
    }

    Popup {
        id: picker
        objectName: "datePickerPopup"
        // The button's own, so a press on it closes the calendar by its click and any other press outside at once. Under
        // the field, `onAboutToShow` setting where along it.
        parent: pickerButton
        y: field.height - pickerButton.y
        onAboutToShow: placement.place(picker, field)
        onWidthChanged: {
            if (visible)
                placement.place(picker, field)
        }
        padding: Theme.spaceOf(2)
        // Focus, so Escape reaches the popup's close policy; the field reports no edit on losing focus alone.
        focus: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent
        // Focus returns to the field, wherever the calendar closes from.
        onClosed: {
            if (root.visible && root.enabled)
                field.forceActiveFocus()
        }

        MorphPopupPlacement {
            id: placement
        }

        background: MorphPopupBackground {
        }

        contentItem: Column {
            spacing: Theme.spaceOf(1)

            Row {
                width: grid.implicitWidth
                spacing: Theme.spaceOf(1)

                MorphSmallButton {
                    id: previousButton
                    objectName: "previousMonth"
                    scheme: Theme.cardScheme
                    Accessible.name: "Previous month"
                    focusPolicy: Qt.NoFocus
                    text: "‹"
                    onClicked: root.stepMonth(-1)
                }

                Label {
                    textFormat: Text.PlainText
                    font: Theme.bodyFont
                    width: grid.implicitWidth - previousButton.implicitWidth - nextButton.implicitWidth -
                           2 * parent.spacing
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                    color: Theme.cardScheme.text
                    objectName: "datePickerMonth"
                    text: root.monthNames[root.pickerMonth] + " " + root.pickerYear
                }

                MorphSmallButton {
                    id: nextButton
                    objectName: "nextMonth"
                    scheme: Theme.cardScheme
                    Accessible.name: "Next month"
                    focusPolicy: Qt.NoFocus
                    text: "›"
                    onClicked: root.stepMonth(1)
                }
            }

            DayOfWeekRow {
                width: grid.implicitWidth
                locale: grid.locale
                delegate: Text {
                    textFormat: Text.PlainText
                    font: Theme.bodyFont
                    color: Theme.cardScheme.muted
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                    text: shortName
                    required property string shortName
                }
            }

            MonthGrid {
                id: grid
                objectName: "datePickerGrid"
                // The C locale: the weekday names are English and the week starts on Monday, whatever the
                // desktop's language, as the month names above are and as `MMM` is.
                locale: Qt.locale("C")
                month: root.pickerMonth
                year: root.pickerYear
                delegate: Item {
                    id: dayCell
                    required property var model
                    objectName: "day_" + model.year + "-" + model.month + "-" + model.day
                    implicitWidth: Math.max(Theme.unitWidth * 2, Theme.unitHeight)
                    implicitHeight: Theme.unitHeight

                    readonly property bool today: {
                        const today = root.ringed
                        return today !== null && model.year === today.year && model.month === today.month
                               && model.day === today.day
                    }
                    readonly property bool chosen: root.chosenDate !== null && model.year === root.chosenDate.year &&
                                                   model.month === root.chosenDate.month &&
                                                   model.day === root.chosenDate.day

                    // A day is a button named by its whole date, which says whether it is the chosen one or today.
                    Accessible.role: Accessible.Button
                    Accessible.name: model.day + " " + root.monthNames[model.month] + " " + model.year
                                     + (dayCell.today ? ", today" : "")
                    Accessible.checkable: true
                    Accessible.checked: dayCell.chosen
                    Accessible.onPressAction: root.pickDay(dayCell.model.year, dayCell.model.month, dayCell.model.day)

                    Rectangle {
                        anchors.fill: parent
                        radius: Theme.radiusControl
                        color: dayCell.chosen ? Theme.cardScheme.accent : "transparent"
                        border.color: dayCell.today ? Theme.cardScheme.accent : "transparent"
                    }

                    Text {
                        textFormat: Text.PlainText
                        font: Theme.bodyFont
                        anchors.centerIn: parent
                        color: dayCell.chosen ? Theme.cardScheme.surface
                                              : dayCell.model.month === root.pickerMonth ? Theme.cardScheme.text
                                                                                         : Theme.cardScheme.muted
                        text: dayCell.model.day
                        Accessible.ignored: true
                    }

                    MouseArea {
                        anchors.fill: parent
                        onClicked: root.pickDay(dayCell.model.year, dayCell.model.month, dayCell.model.day)
                    }
                }
            }
        }
    }
}
