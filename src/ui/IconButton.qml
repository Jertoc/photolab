import QtQuick
import QtQuick.Controls

// A button showing one icon. It has no words, so give it an Accessible.name.
Button {
    id: button
    property string iconName: ""
    // As ActionButton's.
    Keys.onReturnPressed: click()
    Keys.onEnterPressed: click()
    padding: theme.spacing.s
    background: Rectangle {
        implicitWidth: 28
        implicitHeight: 28
        radius: theme.radii.control
        color: button.pressed ? theme.surface.pressed : button.hovered ? theme.surface.hover : theme.surface.clear
        border.width: button.activeFocus ? theme.focus.width : 0
        border.color: theme.focus.ring
    }
    contentItem: Item {
        implicitWidth: icon.implicitWidth
        implicitHeight: icon.implicitHeight
        AppIcon {
            id: icon
            anchors.centerIn: parent
            name: button.iconName
            color: button.enabled ? theme.text.primary : theme.text.disabled
        }
    }
}
