import QtQuick
import QtQuick.Controls

// The background of the fields that take typing: text fields, text areas, and spin boxes.
Rectangle {
    // The field this is the background of.
    required property Item field
    implicitWidth: 120
    implicitHeight: 40
    radius: theme.radii.control
    color: field.enabled ? theme.surface.sunken : theme.surface.clear
    border.width: field.activeFocus ? theme.focus.width : 1
    border.color: field.activeFocus ? theme.focus.ring
        : field.enabled ? theme.border.control : theme.border.disabled
}
