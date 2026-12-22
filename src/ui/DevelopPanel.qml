import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The Develop module's left panel (issue #254): the edit presets, and the open photo's snapshots,
// versions, and history.
Rectangle {
    id: panel
    property bool canEdit: false
    readonly property alias hideButton: heading.hideButton

    signal hide()
    // Before a preset changes the edit, so the window shows the edit.
    signal adjusting()
    // The dialog that saves, imports, exports, and deletes presets.
    signal showPresets()
    // A preset was applied: 1 when it changed the photo, else 0.
    signal presetApplied(int changed)

    // The presets file may have changed since; the dialog reads it again as well.
    readonly property bool listsPresets: visible && workspace.sections.presets
    onListsPresetsChanged: if (listsPresets) backend.reloadEditPresets()

    function applyPreset(name) {
        adjusting()
        const changed = backend.applyEditPresetToCurrent(name)
        presetStatus.text = changed >= 0 ? ""
            : !backend.editPresetsReadable ? qsTr("The edit presets file can't be read. Fix or remove it to use presets.")
            : backend.catalogTransfer ? qsTr("Photo Lab is working on the catalog. Apply the preset when it finishes.")
            : qsTr("That preset no longer exists.")
        if (changed >= 0)
            presetApplied(changed)
    }

    radius: theme.radii.control
    border.color: theme.border.subtle
    color: theme.surface.panel

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: theme.spacing.m
        anchors.rightMargin: theme.spacing.xs
        spacing: theme.spacing.s

        PanelHeader {
            id: heading
            Layout.fillWidth: true
            Layout.rightMargin: theme.spacing.s
            title: qsTr("Presets, history")
            buttonName: "hideDevelopLeft"
            onHide: panel.hide()
        }
        PanelScroll {
            id: scroll
            objectName: "developLeftScroll"
            Layout.fillWidth: true
            Layout.fillHeight: true

            ColumnLayout {
                width: scroll.innerWidth
                spacing: theme.spacing.s

                PanelSection {
                    sectionName: "presets"
                    title: qsTr("Presets")
                    Label {
                        Layout.fillWidth: true
                        visible: backend.editPresets.length === 0
                        text: qsTr("No edit presets yet.")
                        wrapMode: Text.Wrap
                        color: theme.text.secondary
                    }
                    SourceList {
                        objectName: "developPresets"
                        Accessible.name: qsTr("Edit presets")
                        Accessible.description: qsTr("Choosing a preset applies it to the photo.")
                        enabled: panel.canEdit
                        entries: backend.editPresets.map(preset => ({id: preset.name, text: preset.name}))
                        // Applied, not selected: none stays chosen.
                        chosen: "\n"
                        onChose: index => panel.applyPreset(entries[index].id)
                    }
                    Label {
                        id: presetStatus
                        objectName: "developPresetStatus"
                        Layout.fillWidth: true
                        visible: text !== ""
                        wrapMode: Text.Wrap
                        color: theme.text.secondary
                    }
                    ActionButton {
                        objectName: "showEditPresets"
                        Layout.fillWidth: true
                        horizontalPadding: 3
                        text: qsTr("Manage presets…")
                        enabled: panel.canEdit
                        Accessible.description: qsTr("Save, import, export, or delete edit presets.")
                        onClicked: panel.showPresets()
                    }
                }
                HistoryPanel {
                    id: historyPanel
                    objectName: "historyPanel"
                    Layout.fillWidth: true
                    canEdit: panel.canEdit
                }
            }
        }
    }
}
