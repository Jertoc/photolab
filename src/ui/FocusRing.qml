import QtQuick

// The focus ring around what it is anchored to, for what doesn't draw it as its own border. Over the
// photo it has a dark line outside, so it shows on any photo.
Rectangle {
    id: ring
    property bool overPhoto: false
    color: theme.surface.clear
    border.width: theme.focus.width
    border.color: theme.focus.ring
    Rectangle {
        anchors.fill: parent
        anchors.margins: -theme.focus.width
        visible: ring.overPhoto
        radius: ring.radius > 0 ? ring.radius + theme.focus.width : 0
        color: theme.surface.clear
        border.width: theme.focus.width
        border.color: theme.photo.outlineDark
    }
}
