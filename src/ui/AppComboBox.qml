import QtQuick
import QtQuick.Controls

// The app's combo box, for choosing only: its text isn't editable.
ComboBox {
    id: control
    readonly property bool ringed: activeFocus && theme.focusVisible
    leftPadding: theme.spacing.l
    rightPadding: theme.spacing.l + theme.spacing.m + 16
    delegate: AppItemDelegate {
        required property int index
        width: ListView.view ? ListView.view.width : implicitWidth
        text: control.textAt(index)
        font.weight: control.currentIndex === index ? theme.fontWeight.strong : theme.fontWeight.regular
        highlighted: control.highlightedIndex === index
        inOpenList: true
        hoverEnabled: control.hoverEnabled
    }
    indicator: AppIcon {
        x: control.width - width - theme.spacing.l
        y: (control.height - height) / 2
        name: "chevron-down"
        color: control.enabled ? theme.text.primary : theme.text.disabled
    }
    contentItem: Label {
        text: control.displayText
        color: control.enabled ? theme.text.primary : theme.text.disabled
        textFormat: Text.PlainText
        elide: Text.ElideRight
        verticalAlignment: Text.AlignVCenter
    }
    background: Rectangle {
        implicitWidth: 120
        implicitHeight: 40
        radius: theme.radii.control
        color: !control.enabled ? theme.surface.clear
            : control.down ? theme.surface.pressed
            : control.hovered ? theme.surface.hover : theme.surface.raised
        border.width: control.ringed ? theme.focus.width : 1
        border.color: control.ringed ? theme.focus.ring
            : control.enabled ? theme.border.control : theme.border.disabled
        FeedbackBehavior on color {}
    }
    readonly property Transition fade: MenuTransition {}
    popup: Popup {
        enter: theme.motion.reveal > 0 ? control.fade : null
        y: control.height
        width: control.width
        height: Math.min(contentItem.implicitHeight + topPadding + bottomPadding,
                         control.Window.height - topMargin - bottomMargin)
        topMargin: theme.spacing.m
        bottomMargin: theme.spacing.m
        padding: theme.spacing.xs
        contentItem: ListView {
            clip: true
            implicitHeight: contentHeight
            model: control.delegateModel
            currentIndex: control.highlightedIndex
            highlightMoveDuration: 0
            ScrollBar.vertical: AppScrollBar {}
        }
        background: Rectangle {
            radius: theme.radii.control
            color: theme.surface.menu
            border.color: theme.border.control
        }
    }
}
