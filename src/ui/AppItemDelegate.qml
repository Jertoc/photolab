import QtQuick
import QtQuick.Controls

// A row of an open list or of a panel's list.
ItemDelegate {
    id: control
    // Set back from the others, yet still readable and usable.
    property bool muted: false
    // A row of an open combo box, which the keyboard moves among without giving it the focus.
    property bool inOpenList: false
    readonly property bool ringed: theme.focusVisible && (activeFocus || inOpenList && highlighted)
    padding: theme.spacing.m
    horizontalPadding: theme.spacing.l
    background: Rectangle {
        radius: theme.radii.control
        color: control.pressed ? theme.surface.pressed
            : control.hovered ? theme.surface.hover
            : control.highlighted ? theme.surface.selected : theme.surface.clear
        border.width: control.ringed ? theme.focus.width : control.highlighted ? 1 : 0
        border.color: control.ringed ? theme.focus.ring : theme.border.control
        FeedbackBehavior on color {}
    }
    contentItem: Label {
        text: control.text
        color: !control.enabled ? theme.text.disabled : control.muted ? theme.text.secondary : theme.text.primary
        elide: Text.ElideRight
        verticalAlignment: Text.AlignVCenter
    }
}
