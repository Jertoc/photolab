import QtQuick
import QtQuick.Controls

// The app's scroll bar: there while its view scrolls or the pointer is on it, and a moment after.
ScrollBar {
    id: bar
    readonly property bool shown: policy === ScrollBar.AlwaysOn || active && size < 1
    property bool lingering: false
    onShownChanged: {
        lingering = !shown
        if (!shown)
            hold.restart()
    }
    Timer {
        id: hold
        interval: 450
        onTriggered: bar.lingering = false
    }
    contentItem: Rectangle {
        implicitWidth: 6
        implicitHeight: 6
        radius: Math.min(width, height) / 2
        color: bar.pressed ? theme.text.secondary : bar.hovered ? theme.border.hover : theme.border.control
        opacity: bar.shown || bar.lingering ? 1 : 0
        FeedbackBehavior on color {}
        Behavior on opacity {
            enabled: theme.motion.reveal > 0
            NumberAnimation { duration: theme.motion.reveal }
        }
    }
}
