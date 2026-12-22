import QtQuick
import QtQuick.Controls

// The app's one-line text field.
TextField {
    id: control
    color: enabled ? theme.text.primary : theme.text.disabled
    placeholderTextColor: enabled ? theme.text.secondary : theme.text.disabled
    selectionColor: theme.accent
    selectedTextColor: theme.text.onAccent
    background: FieldFrame { field: control; hovered: control.hovered }
}
