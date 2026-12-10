import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

// A modal dialog centred over the window, in the app's colours.
Dialog {
    id: dialog
    property color lineColor: Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.18))
    property bool rightToLeft: Qt.application.layoutDirection === Qt.RightToLeft
    anchors.centerIn: Overlay.overlay
    modal: true
    focus: true
    Overlay.modal: Rectangle { color: "#88000000" }
    Material.roundedScale: theme.radius
    background: Rectangle {
        color: theme.background
        border.color: dialog.lineColor
        radius: theme.radius
    }
}
