import QtQuick

// The background of a thumbnail's tile, in the filmstrip and the library's grid alike (issue #255). The
// chosen tile has the accent's edge; with the keyboard on it, a ring inside that as well.
Rectangle {
    id: frame
    property bool hovered: false
    property bool pressed: false
    // The photo that is open, or that the grid is on.
    property bool chosen: false
    // Marked for review.
    property bool marked: false
    property bool ringed: false

    radius: theme.radii.control
    color: !enabled ? theme.surface.clear : pressed ? theme.surface.pressed : hovered ? theme.surface.hover
        : chosen || marked ? theme.surface.selected : theme.surface.card
    border.width: chosen ? theme.focus.width : 1
    border.color: !enabled ? theme.border.disabled : chosen || marked ? theme.accent : theme.border.subtle
    FeedbackBehavior on color {}
    FocusRing {
        objectName: "focusRing"
        anchors.fill: parent
        anchors.margins: theme.focus.width + 1
        radius: theme.radii.small
        visible: frame.chosen && frame.ringed
    }
}
