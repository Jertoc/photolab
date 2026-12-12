import QtQuick
import QtQuick.Controls

// A small caption over a corner of a photo pane, saying what the pane shows (issue #16).
Rectangle {
    id: label
    property alias text: caption.text
    x: 6
    y: 6
    z: 2
    width: Math.min(caption.implicitWidth + 12, parent ? parent.width - 12 : caption.implicitWidth + 12)
    height: caption.implicitHeight + 6
    radius: theme.radius
    color: Qt.rgba(theme.background.r, theme.background.g, theme.background.b, 0.8)
    visible: text !== ""
    Label {
        id: caption
        anchors.centerIn: parent
        width: parent.width - 12
        elide: Text.ElideRight
        textFormat: Text.PlainText
        horizontalAlignment: Text.AlignHCenter
    }
}
