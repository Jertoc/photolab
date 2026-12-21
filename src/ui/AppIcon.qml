import QtQuick
import QtQuick.Window
import QtQuick.Controls.impl

// One of the app's icons (src/ui/icons), drawn in any colour. The SVG is rendered at the size it takes
// on the screen's own pixels, so it stays sharp at every scaling. The control it is in carries its
// accessible name.
Item {
    id: icon
    property string name: ""
    property color color: theme.text.primary
    property int size: 16
    // As Main.qml: Qt 6.11 exposes the window's ratio, including fractional Wayland scaling.
    readonly property real pixelRatio: Math.max(1, (Window.window ? Window.window["devicePixelRatio"] : undefined)
                                                   ?? Screen.devicePixelRatio)

    implicitWidth: size
    implicitHeight: size
    Accessible.ignored: true

    ColorImage {
        anchors.centerIn: parent
        width: icon.size
        height: icon.size
        source: icon.name ? "qrc:/icons/" + icon.name + ".svg" : ""
        sourceSize: Qt.size(Math.ceil(icon.size * icon.pixelRatio), Math.ceil(icon.size * icon.pixelRatio))
        color: icon.color
    }
}
