import QtQuick
import QtQuick.Controls

// The app's slider. Its height may be set lower than its own in a compact panel. A range on both sides
// of 0 is filled from 0, marked by a tick, and any other from its start (issue #255). Neither the thumb
// nor the fill ever moves on its own: they are where the value is.
Slider {
    id: control
    readonly property bool bipolar: Math.min(from, to) < 0 && Math.max(from, to) > 0
    // Where the fill starts, from 0 to 1 along the slider.
    readonly property real origin: bipolar ? -from / (to - from) : 0
    readonly property bool ringed: activeFocus && theme.focusVisible
    topPadding: 5
    bottomPadding: 5
    leftPadding: theme.focus.width
    rightPadding: theme.focus.width
    background: Rectangle {
        id: track
        objectName: "sliderTrack"
        // The thumb's middle at a position from 0 to 1.
        function middle(position) { return control.handle.width / 2 + position * (width - control.handle.width) }
        x: control.leftPadding
        y: control.topPadding + (control.availableHeight - height) / 2
        implicitWidth: 120
        implicitHeight: 4
        width: control.availableWidth
        height: implicitHeight
        radius: height / 2
        color: control.enabled ? theme.state.track : theme.border.disabled
        Rectangle {
            objectName: "sliderOrigin"
            visible: control.bipolar
            anchors.verticalCenter: parent.verticalCenter
            x: track.middle(control.origin) - width / 2
            width: 2
            height: 10
            color: parent.color
        }
        Rectangle {
            objectName: "sliderFill"
            readonly property real start: control.bipolar ? track.middle(control.origin) : 0
            readonly property real end: track.middle(control.visualPosition)
            x: Math.min(start, end)
            width: Math.abs(end - start)
            height: parent.height
            radius: parent.radius
            color: control.enabled ? theme.state.trackFill : theme.border.disabled
        }
    }
    handle: Rectangle {
        objectName: "sliderThumb"
        x: control.leftPadding + control.visualPosition * (control.availableWidth - width)
        y: control.topPadding + (control.availableHeight - height) / 2
        implicitWidth: 16
        implicitHeight: 16
        radius: width / 2
        color: !control.enabled ? theme.text.disabled : control.pressed ? theme.state.thumbPressed
            : control.hovered ? theme.state.thumbHover : theme.state.thumb
        border.width: 2
        border.color: theme.state.thumbBorder
        FeedbackBehavior on color {}
        FocusRing {
            objectName: "focusRing"
            anchors.fill: parent
            anchors.margins: -theme.focus.width
            radius: width / 2
            visible: control.ringed
        }
    }
}
