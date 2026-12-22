import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The top row of a left panel (issue #254): its name, and the button that hides it.
RowLayout {
    id: header
    property string title: ""
    property string buttonName: ""
    readonly property alias hideButton: button
    signal hide()
    spacing: theme.spacing.s
    Label {
        Layout.fillWidth: true
        Layout.leftMargin: theme.spacing.s
        text: header.title
        elide: Text.ElideRight
        font.weight: theme.fontWeight.strong
        Accessible.role: Accessible.Heading
    }
    IconButton {
        id: button
        objectName: header.buttonName
        iconName: "chevron-left"
        Accessible.name: qsTr("Hide the left panel")
        onClicked: header.hide()
    }
}
