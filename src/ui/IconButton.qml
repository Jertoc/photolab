import QtQuick
import QtQuick.Controls

// A button showing one icon. It has no words, so give it an Accessible.name, which its tooltip says too.
Button {
    id: button
    property string iconName: ""
    readonly property bool ringed: activeFocus && theme.focusVisible
    // As ActionButton's.
    Keys.onReturnPressed: click()
    Keys.onEnterPressed: click()
    padding: theme.spacing.s
    IconTip { control: button }
    background: Rectangle {
        implicitWidth: 28
        implicitHeight: 28
        radius: theme.radii.control
        color: !button.enabled ? theme.surface.clear : button.pressed ? theme.surface.pressed
            : button.hovered ? theme.surface.hover : theme.surface.clear
        border.width: button.ringed ? theme.focus.width : 0
        border.color: theme.focus.ring
        FeedbackBehavior on color {}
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
