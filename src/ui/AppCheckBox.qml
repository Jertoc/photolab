import QtQuick
import QtQuick.Controls

// The app's check box.
CheckBox {
    id: control
    padding: 7
    horizontalPadding: theme.spacing.s
    spacing: theme.spacing.m
    indicator: Rectangle {
        x: control.leftPadding
        y: control.topPadding + (control.availableHeight - height) / 2
        implicitWidth: 18
        implicitHeight: 18
        radius: theme.radii.small
        readonly property bool filled: control.checkState !== Qt.Unchecked && control.enabled
        color: filled ? theme.accent : control.pressed ? theme.surface.pressed : theme.surface.sunken
        border.color: filled ? theme.accent : control.enabled ? theme.border.control : theme.border.disabled
        AppIcon {
            anchors.centerIn: parent
            visible: control.checkState !== Qt.Unchecked
            name: control.checkState === Qt.PartiallyChecked ? "minus" : "check"
            color: control.enabled ? theme.text.onAccent : theme.text.disabled
        }
        Rectangle {
            anchors.fill: parent
            anchors.margins: -theme.focus.width - 1
            radius: parent.radius + theme.focus.width + 1
            color: theme.surface.clear
            border.width: theme.focus.width
            border.color: theme.focus.ring
            visible: control.activeFocus
        }
    }
    contentItem: Label {
        leftPadding: control.indicator.width + (control.text ? control.spacing : 0)
        text: control.text
        color: control.enabled ? theme.text.primary : theme.text.disabled
        elide: Text.ElideRight
        verticalAlignment: Text.AlignVCenter
    }
}
