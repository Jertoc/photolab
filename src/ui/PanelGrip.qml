import QtQuick

// The edge of a panel that resizes it (issue #254), dragged or moved with the arrow keys. The panel's
// owner limits the size.
Item {
    id: grip
    // Upright, between panels side by side, or lying above the filmstrip.
    property bool upright: true
    // 1 where moving right or down makes the panel larger, -1 where left or up does.
    property int direction: 1
    property real size: 0
    signal resized(real size)

    activeFocusOnTab: true
    implicitWidth: 8
    implicitHeight: 8
    Accessible.role: Accessible.Grip
    readonly property bool ringed: activeFocus && theme.focusVisible
    function step(towards) { resized(size + towards * direction * 10) }
    Keys.onLeftPressed: event => { if (upright) step(-1); else event.accepted = false }
    Keys.onRightPressed: event => { if (upright) step(1); else event.accepted = false }
    Keys.onUpPressed: event => { if (!upright) step(-1); else event.accepted = false }
    Keys.onDownPressed: event => { if (!upright) step(1); else event.accepted = false }

    Rectangle {
        anchors.centerIn: parent
        width: grip.upright ? 4 : 48
        height: grip.upright ? 48 : 4
        radius: theme.radii.small
        color: grip.ringed ? theme.focus.ring : drag.active ? theme.border.hover
            : hover.hovered ? theme.border.control : theme.border.subtle
        FeedbackBehavior on color {}
    }
    HoverHandler {
        id: hover
        cursorShape: grip.upright ? Qt.SplitHCursor : Qt.SplitVCursor
    }
    DragHandler {
        id: drag
        target: null
        property real startSize: 0
        onActiveChanged: if (active) startSize = grip.size
        // In the window's coordinates, since the grip moves with the panel it resizes.
        onCentroidChanged: {
            if (!active)
                return
            const moved = grip.upright ? centroid.scenePosition.x - centroid.scenePressPosition.x
                                       : centroid.scenePosition.y - centroid.scenePressPosition.y
            grip.resized(startSize + grip.direction * moved)
        }
    }
}
