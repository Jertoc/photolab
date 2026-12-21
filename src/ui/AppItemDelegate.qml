import QtQuick
import QtQuick.Controls

// A row of an open list or of a panel's list.
ItemDelegate {
    id: control
    // Set back from the others, yet still readable and usable.
    property bool muted: false
    padding: theme.spacing.m
    horizontalPadding: theme.spacing.l
    background: Rectangle {
        radius: theme.radii.control
        color: control.pressed ? theme.surface.pressed
            : control.hovered || control.highlighted ? theme.surface.selected : theme.surface.clear
        border.width: control.highlighted || control.activeFocus ? theme.focus.width : 0
        border.color: theme.focus.ring
    }
    contentItem: Label {
        text: control.text
        color: !control.enabled ? theme.text.disabled : control.muted ? theme.text.secondary : theme.text.primary
        elide: Text.ElideRight
        verticalAlignment: Text.AlignVCenter
    }
}
