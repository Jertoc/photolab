import QtQuick
import QtQuick.Controls

// Shows that something is under way: an arc that turns, or with reduced motion stands still. What is
// under way is said in words beside it or by what it covers.
BusyIndicator {
    id: control
    padding: theme.spacing.s
    contentItem: Item {
        implicitWidth: 32
        implicitHeight: 32
        AppIcon {
            id: arc
            anchors.centerIn: parent
            size: Math.max(12, Math.floor(Math.min(parent.width, parent.height)))
            visible: control.running
            name: "busy"
            color: theme.text.secondary
            RotationAnimation on rotation {
                running: control.running && control.visible && theme.motion.busy > 0
                from: 0
                to: 360
                loops: Animation.Infinite
                duration: theme.motion.busy
                onStopped: arc.rotation = 0
            }
        }
    }
}
