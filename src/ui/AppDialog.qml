import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

// A modal dialog centred over the window, in the app's colours.
Dialog {
    id: dialog
    property color lineColor: Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.18))
    anchors.centerIn: Overlay.overlay
    readonly property real fittedHeight: Math.min(implicitHeight, Overlay.overlay.height - 24)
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
