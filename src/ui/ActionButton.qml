import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

// The app's standard button, in the window's panel and line colours.
Button {
    id: action
    property color panelColor: Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.05))
    property color lineColor: Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.18))
    // Text.Wrap where a narrow place caps the button's width (the crop column, issue #173).
    property int wrapMode: Text.NoWrap
    Material.roundedScale: theme.radius
    padding: 10
    topInset: 5
    bottomInset: 5
    background: Rectangle {
        radius: theme.radius
        border.color: action.activeFocus ? theme.accent : action.lineColor
        color: action.enabled && action.highlighted ? theme.accent
            : action.hovered || action.pressed ? action.lineColor : action.panelColor
    }
    contentItem: Label {
        text: action.text
        color: action.highlighted && action.enabled ? theme.accentForeground : theme.foreground
        opacity: action.enabled ? 1 : 0.5
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        wrapMode: action.wrapMode
    }
}
