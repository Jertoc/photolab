import QtQuick
import QtQuick.Controls

// An entry of an AppMenu: an action, a choice that can be checked, or a menu of its own.
MenuItem {
    id: control
    padding: theme.spacing.m
    horizontalPadding: theme.spacing.l
    spacing: theme.spacing.m
    // The pointer highlights an entry as the keyboard does; only the keyboard has the ring.
    readonly property bool ringed: highlighted && theme.focusVisible
    indicator: Rectangle {
        x: control.leftPadding
        y: (control.height - height) / 2
        implicitWidth: 18
        implicitHeight: 18
        visible: control.checkable
        radius: theme.radii.small
        color: !control.enabled ? theme.surface.clear : control.checked ? theme.accent : theme.surface.sunken
        border.color: !control.enabled ? theme.border.disabled : control.checked ? theme.accent : theme.border.control
        AppIcon {
            anchors.centerIn: parent
            visible: control.checked
            name: "check"
            color: control.enabled ? theme.text.onAccent : theme.text.disabled
        }
    }
    arrow: AppIcon {
        x: control.width - width - control.rightPadding
        y: (control.height - height) / 2
        visible: !!control.subMenu
        name: "chevron-right"
        color: control.enabled ? theme.text.primary : theme.text.disabled
    }
    contentItem: Label {
        leftPadding: control.checkable ? 18 + control.spacing : 0
        rightPadding: control.subMenu ? 16 + control.spacing : 0
        text: control.text
        color: control.enabled ? theme.text.primary : theme.text.disabled
        elide: Text.ElideRight
        verticalAlignment: Text.AlignVCenter
    }
    background: Rectangle {
        implicitWidth: 220
        x: theme.spacing.xs
        width: control.width - 2 * theme.spacing.xs
        height: control.height
        radius: theme.radii.control
        color: !control.enabled ? theme.surface.clear : control.down ? theme.surface.pressed
            : control.highlighted ? theme.surface.hover : theme.surface.clear
        border.width: control.ringed ? theme.focus.width : 0
        border.color: theme.focus.ring
        FeedbackBehavior on color {}
    }
}
