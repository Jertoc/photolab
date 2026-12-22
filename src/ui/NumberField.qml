import QtQuick
import QtQuick.Controls

// A slider's value as a field (issue #254): it reads as the value with its unit, and takes a plain
// number while it has the focus. Enter or leaving the field commits what was typed, and Escape puts
// the value back. It takes nothing but a number, and its owner limits the number to the slider's range.
TextField {
    id: field
    // The value as shown, such as "0.50 EV", and as edited, such as "0.50".
    property string shown: ""
    property string plain: ""
    // Text that was typed and differs from the value.
    signal committed(string typed)
    // Enter or Escape is done with the field, so its slider takes the focus.
    signal done()

    function refresh() {
        text = activeFocus ? plain : shown
        if (activeFocus)
            selectAll()
        else
            cursorPosition = 0
    }
    function commit() {
        if (text !== plain)
            committed(text)
        refresh()
    }
    Component.onCompleted: refresh()
    onShownChanged: refresh()
    onPlainChanged: refresh()
    // What is typed is for the photo it was typed on.
    readonly property string photo: backend.photoKey
    onPhotoChanged: refresh()
    onActiveFocusChanged: {
        if (!activeFocus && text !== plain)
            committed(text)
        refresh()
    }

    // The field's own keys come before the window's shortcuts, such as Enter's Apply crop.
    Keys.onShortcutOverride: event => {
        event.accepted = event.key === Qt.Key_Return || event.key === Qt.Key_Enter || event.key === Qt.Key_Escape
    }
    Keys.onReturnPressed: { commit(); done() }
    Keys.onEnterPressed: { commit(); done() }
    Keys.onEscapePressed: { refresh(); done() }

    RegularExpressionValidator { id: number; regularExpression: /[-+]?[0-9]*[.]?[0-9]*/ }
    validator: activeFocus ? number : null
    inputMethodHints: Qt.ImhFormattedNumbersOnly
    maximumLength: 12
    horizontalAlignment: TextInput.AlignRight
    padding: 0
    leftPadding: theme.spacing.s
    rightPadding: theme.spacing.s
    implicitHeight: 24
    color: !enabled ? theme.text.disabled : activeFocus ? theme.text.primary : theme.text.secondary
    selectionColor: theme.accent
    selectedTextColor: theme.text.onAccent
    background: Rectangle {
        radius: theme.radii.small
        color: field.enabled ? theme.surface.sunken : theme.surface.clear
        border.width: field.activeFocus ? theme.focus.width : 1
        border.color: field.activeFocus ? theme.focus.ring
            : !field.enabled ? theme.border.disabled : field.hovered ? theme.border.control : theme.border.subtle
    }
}
