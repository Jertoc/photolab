import QtQuick
import QtQuick.Controls

// The app's slider. Its height may be set lower than its own in a compact panel.
Slider {
    id: control
    topPadding: 5
    bottomPadding: 5
    leftPadding: theme.focus.width
    rightPadding: theme.focus.width
    background: Rectangle {
        x: control.leftPadding
        y: control.topPadding + (control.availableHeight - height) / 2
        implicitWidth: 120
        implicitHeight: 4
        width: control.availableWidth
        height: implicitHeight
        radius: height / 2
        color: control.enabled ? theme.state.track : theme.border.disabled
        Rectangle {
            width: control.visualPosition * parent.width
            height: parent.height
            radius: parent.radius
            color: control.enabled ? theme.state.trackFill : theme.border.disabled
        }
    }
    handle: Rectangle {
        x: control.leftPadding + control.visualPosition * (control.availableWidth - width)
        y: control.topPadding + (control.availableHeight - height) / 2
        implicitWidth: 16
        implicitHeight: 16
        radius: width / 2
        color: control.enabled ? theme.state.thumb : theme.text.disabled
        border.width: 2
        border.color: theme.state.thumbBorder
        Rectangle {
            anchors.fill: parent
            anchors.margins: -theme.focus.width
            radius: width / 2
            color: theme.surface.clear
            border.width: theme.focus.width
            border.color: theme.focus.ring
            visible: control.activeFocus
        }
    }
}
