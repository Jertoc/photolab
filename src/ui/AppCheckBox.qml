import QtQuick
import QtQuick.Controls

// The app's check box.
CheckBox {
    id: control
    padding: 7
    horizontalPadding: theme.spacing.s
    spacing: theme.spacing.m
    readonly property bool ringed: activeFocus && theme.focusVisible
    indicator: Rectangle {
        x: control.leftPadding
        y: control.topPadding + (control.availableHeight - height) / 2
        implicitWidth: 18
        implicitHeight: 18
        radius: theme.radii.small
        readonly property bool filled: control.checkState !== Qt.Unchecked && control.enabled
        color: filled ? (control.pressed ? theme.state.accentPressed : control.hovered ? theme.state.accentHover : theme.accent)
            : !control.enabled ? theme.surface.clear : control.pressed ? theme.surface.pressed
            : control.hovered ? theme.surface.hover : theme.surface.sunken
        border.color: filled ? color : control.enabled ? theme.border.control : theme.border.disabled
        FeedbackBehavior on color {}
        AppIcon {
            anchors.centerIn: parent
            visible: control.checkState !== Qt.Unchecked
            name: control.checkState === Qt.PartiallyChecked ? "minus" : "check"
            color: control.enabled ? theme.text.onAccent : theme.text.disabled
        }
        FocusRing {
            objectName: "focusRing"
            anchors.fill: parent
            anchors.margins: -theme.focus.width - 1
            radius: theme.radii.small + theme.focus.width + 1
            visible: control.ringed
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
