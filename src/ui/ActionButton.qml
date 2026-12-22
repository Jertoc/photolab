import QtQuick
import QtQuick.Controls

// The app's standard button; highlighted for the main action of its place.
Button {
    id: action
    // Text.Wrap where a narrow place caps the button's width (the crop column, issue #173).
    property int wrapMode: Text.NoWrap
    // An icon after the words, such as a menu's chevron.
    property string iconName: ""
    // Shown as chosen: checked, or for a module the open one.
    property bool chosen: checked
    readonly property bool accented: highlighted && enabled
    readonly property bool ringed: activeFocus && theme.focusVisible
    readonly property color ink: !enabled ? theme.text.disabled : accented ? theme.text.onAccent
        : chosen ? theme.accent : theme.text.primary
    // The window's shortcuts have Space in Develop, and not every desktop presses a button with Return.
    Keys.onReturnPressed: click()
    Keys.onEnterPressed: click()
    padding: 10
    horizontalPadding: theme.spacing.xl
    rightPadding: horizontalPadding + (iconName ? 16 : 0)
    topInset: 5
    bottomInset: 5
    background: Rectangle {
        radius: theme.radii.control
        color: action.accented
            ? (action.pressed ? theme.state.accentPressed : action.hovered ? theme.state.accentHover : theme.accent)
            : !action.enabled ? theme.surface.clear
            : action.pressed ? theme.surface.pressed
            : action.hovered ? theme.surface.hover
            : action.chosen ? theme.surface.selected : theme.surface.raised
        border.width: action.accented ? 0 : action.ringed ? theme.focus.width : 1
        border.color: action.ringed ? theme.focus.ring
            : action.enabled ? theme.border.control : theme.border.disabled
        FeedbackBehavior on color {}
        // On the accent itself the ring would not show, so it is dark and inside the edge.
        Rectangle {
            anchors.fill: parent
            anchors.margins: theme.focus.width
            visible: action.ringed && action.accented
            radius: Math.max(0, parent.radius - theme.focus.width)
            color: theme.surface.clear
            border.width: theme.focus.width
            border.color: theme.focus.onAccent
        }
        AppIcon {
            anchors.right: parent.right
            anchors.rightMargin: theme.spacing.s
            anchors.verticalCenter: parent.verticalCenter
            visible: action.iconName !== ""
            name: action.iconName
            color: action.ink
        }
    }
    contentItem: Label {
        text: action.text
        color: action.ink
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        wrapMode: action.wrapMode
    }
}
