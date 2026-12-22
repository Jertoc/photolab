import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A place beside the photo or the library for a panel (issue #254): the panel with the grip that
// resizes it, or, while it is hidden, a narrow rail that shows it again.
RowLayout {
    id: side
    property bool onLeft: true
    property bool shown: true
    property real panelWidth: 220
    // Said with Show and Resize, such as "left panel".
    property string panelName: ""
    property string railName: ""
    property string gripName: ""
    // The panel's own hide button, which has the focus once the rail has shown the panel.
    property Item hideButton: null
    default property alias content: holder.data
    signal toggled()
    signal resized(real width)

    // The panel shows or hides; the focus moves to the rail when it was in the panel.
    function toggle() {
        let item = side.Window.activeFocusItem
        while (item && item !== holder)
            item = item.parent
        toggled()
        if (item && !shown)
            rail.forceActiveFocus(Qt.OtherFocusReason)
    }

    onShownChanged: if (shown) reveal.play()
    readonly property RevealAnimation reveal: RevealAnimation { target: holder }

    spacing: 0
    layoutDirection: onLeft ? Qt.LeftToRight : Qt.RightToLeft
    Layout.fillHeight: true

    Item {
        id: holder
        visible: side.shown
        Layout.preferredWidth: side.panelWidth
        Layout.fillHeight: true
    }
    PanelGrip {
        objectName: side.gripName
        visible: side.shown
        Layout.fillHeight: true
        direction: side.onLeft ? 1 : -1
        size: side.panelWidth
        Accessible.name: qsTr("Resize the %1").arg(side.panelName)
        onResized: size => side.resized(size)
    }
    AbstractButton {
        id: rail
        objectName: side.railName
        visible: !side.shown
        Layout.preferredWidth: 16
        Layout.fillHeight: true
        Layout.leftMargin: side.onLeft ? 0 : theme.spacing.s
        Layout.rightMargin: side.onLeft ? theme.spacing.s : 0
        Accessible.name: qsTr("Show the %1").arg(side.panelName)
        readonly property bool ringed: activeFocus && theme.focusVisible
        IconTip { control: rail }
        Keys.onReturnPressed: click()
        Keys.onEnterPressed: click()
        onClicked: {
            side.toggled()
            if (side.hideButton)
                side.hideButton.forceActiveFocus(Qt.OtherFocusReason)
        }
        background: Rectangle {
            radius: theme.radii.control
            color: rail.pressed ? theme.surface.pressed : rail.hovered ? theme.surface.hover : theme.surface.panel
            border.width: rail.ringed ? theme.focus.width : 1
            border.color: rail.ringed ? theme.focus.ring : theme.border.subtle
            FeedbackBehavior on color {}
        }
        contentItem: Item {
            AppIcon { anchors.centerIn: parent; name: side.onLeft ? "chevron-right" : "chevron-left" }
        }
    }
}
