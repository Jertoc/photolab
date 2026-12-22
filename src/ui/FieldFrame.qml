import QtQuick
import QtQuick.Controls

// The background of the fields that take typing: text fields, text areas, and spin boxes. The keyboard
// in a field has the focus ring; a click there only colors the edge, beside the text cursor.
Rectangle {
    // The field this is the background of.
    required property Item field
    property bool hovered: false
    readonly property bool ringed: field.activeFocus && theme.focusVisible
    // The edge at rest.
    property color edge: theme.border.control
    implicitWidth: 120
    implicitHeight: 40
    radius: theme.radii.control
    color: field.enabled ? theme.surface.sunken : theme.surface.clear
    border.width: ringed ? theme.focus.width : 1
    border.color: !field.enabled ? theme.border.disabled : field.activeFocus ? theme.focus.ring
        : hovered ? theme.border.hover : edge
}
