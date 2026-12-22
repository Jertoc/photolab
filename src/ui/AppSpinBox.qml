import QtQuick
import QtQuick.Controls

// The app's number field, with a button at each end.
SpinBox {
    id: control
    padding: theme.spacing.xs
    leftPadding: down.indicator.width + padding
    rightPadding: up.indicator.width + padding
    contentItem: TextInput {
        text: control.displayText
        font: control.font
        color: control.enabled ? theme.text.primary : theme.text.disabled
        selectionColor: theme.accent
        selectedTextColor: theme.text.onAccent
        horizontalAlignment: Qt.AlignHCenter
        verticalAlignment: Qt.AlignVCenter
        readOnly: !control.editable
        validator: control.validator
        inputMethodHints: control.inputMethodHints
        clip: width < implicitWidth
    }
    component StepButton: Item {
        id: step
        property string iconName
        property bool active: false
        property bool held: false
        property bool pointed: false
        implicitWidth: 28
        implicitHeight: 40
        Rectangle {
            anchors.fill: parent
            // Inside the field's border.
            anchors.margins: theme.focus.width
            radius: theme.radii.small
            color: !step.active ? theme.surface.clear : step.held ? theme.surface.pressed
                : step.pointed ? theme.surface.hover : theme.surface.clear
            FeedbackBehavior on color {}
        }
        AppIcon {
            anchors.centerIn: parent
            name: step.iconName
            color: step.active ? theme.text.primary : theme.text.disabled
        }
    }
    down.indicator: StepButton {
        height: control.height
        iconName: "minus"
        active: control.enabled && (control.wrap || control.value > Math.min(control.from, control.to))
        held: control.down.pressed
        pointed: control.down.hovered
    }
    up.indicator: StepButton {
        x: control.width - width
        height: control.height
        iconName: "plus"
        active: control.enabled && (control.wrap || control.value < Math.max(control.from, control.to))
        held: control.up.pressed
        pointed: control.up.hovered
    }
    background: FieldFrame {
        field: control
        hovered: control.hovered
        implicitWidth: 130
    }
}
