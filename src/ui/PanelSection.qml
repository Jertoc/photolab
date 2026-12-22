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
    onExpandedChanged: if (expanded) reveal.play()
    readonly property RevealAnimation reveal: RevealAnimation { target: body }

    AbstractButton {
        id: header
        objectName: section.sectionName + "Section"
        Layout.fillWidth: true
        implicitHeight: 30
        readonly property bool ringed: activeFocus && theme.focusVisible
        text: section.title
        Accessible.name: section.title
        Accessible.description: section.expanded ? qsTr("Expanded section") : qsTr("Collapsed section")
        Keys.onReturnPressed: click()
        Keys.onEnterPressed: click()
        onClicked: workspace.setSection(section.sectionName, !section.expanded)
        background: Rectangle {
            radius: theme.radii.control
            color: !header.enabled ? theme.surface.clear : header.pressed ? theme.surface.pressed
                : header.hovered ? theme.surface.hover : theme.surface.raised
            border.width: header.ringed ? theme.focus.width : 0
            border.color: theme.focus.ring
            FeedbackBehavior on color {}
        }
        contentItem: RowLayout {
            spacing: theme.spacing.s
            AppIcon {
                Layout.leftMargin: theme.spacing.s
                name: "chevron-right"
                color: header.enabled ? theme.text.primary : theme.text.disabled
                rotation: section.expanded ? 90 : 0
                Behavior on rotation {
                    enabled: theme.motion.reveal > 0
                    NumberAnimation { duration: theme.motion.reveal; easing.type: Easing.OutCubic }
                }
            }
            Label {
                Layout.fillWidth: true
                text: header.text
                color: header.enabled ? theme.text.primary : theme.text.disabled
                elide: Text.ElideRight
                font.weight: theme.fontWeight.strong
            }
        }
    }
    ColumnLayout {
        id: body
        objectName: section.sectionName + "SectionRows"
        visible: section.expanded
        Layout.fillWidth: true
        Layout.bottomMargin: theme.spacing.s
        spacing: theme.spacing.s
    }
}
