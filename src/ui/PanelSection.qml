import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A section of a side panel (issue #254): a header that expands and collapses it, and its rows.
// Whether it is expanded is kept in the workspace layout under its name.
ColumnLayout {
    id: section
    required property string sectionName
    property string title: ""
    default property alias rows: body.data
    readonly property bool expanded: workspace.sections[sectionName] ?? true
    readonly property alias header: header

    Layout.fillWidth: true
    spacing: theme.spacing.s

    AbstractButton {
        id: header
        objectName: section.sectionName + "Section"
        Layout.fillWidth: true
        implicitHeight: 30
        text: section.title
        Accessible.name: section.title
        Accessible.description: section.expanded ? qsTr("Expanded section") : qsTr("Collapsed section")
        Keys.onReturnPressed: click()
        Keys.onEnterPressed: click()
        onClicked: workspace.setSection(section.sectionName, !section.expanded)
        background: Rectangle {
            radius: theme.radii.control
            color: header.pressed ? theme.surface.pressed : header.hovered ? theme.surface.hover : theme.surface.raised
            border.width: header.activeFocus ? theme.focus.width : 0
            border.color: theme.focus.ring
        }
        contentItem: RowLayout {
            spacing: theme.spacing.s
            AppIcon {
                Layout.leftMargin: theme.spacing.s
                name: section.expanded ? "chevron-down" : "chevron-right"
            }
            Label {
                Layout.fillWidth: true
                text: header.text
                elide: Text.ElideRight
                font.weight: theme.fontWeight.strong
            }
        }
    }
    ColumnLayout {
        id: body
        visible: section.expanded
        Layout.fillWidth: true
        Layout.bottomMargin: theme.spacing.s
        spacing: theme.spacing.s
    }
}
