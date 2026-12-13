import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Edit presets (issue #15): apply one to the open photo or the marked photos, export or delete it,
// save the open photo's settings as one, or import one from a file.
AppDialog {
    id: presets

    // The photos to apply a preset to; empty applies to the open photo, where saving is offered too.
    property var keys: []
    readonly property bool forCurrent: keys.length === 0

    // A preset was applied: changed is how many photos it changed. (Not "applied", which Dialog has.)
    signal presetApplied(int changed)

    function openFor(targets) {
        keys = targets
        backend.reloadEditPresets()
        presetName.text = ""
        // A file Photo Lab can't read shows no presets; say why rather than show an empty list.
        status.text = backend.editPresetsReadable ? "" : qsTr("The edit presets file can't be read. Fix or remove it to save presets.")
        open()
    }

    function message(result, name) {
        switch (result) {
        case "saved": return qsTr("Preset saved.")
        case "deleted": return qsTr("Preset deleted.")
        case "invalidName": return qsTr("Name the preset with 1 to 64 characters.")
        case "invalid": return qsTr("Choose at least one group of settings.")
        case "noPhoto": return qsTr("Open a photo to save its settings as a preset.")
        case "unreadable": return qsTr("The edit presets file can't be read, so it was left unchanged.")
        case "missing": return qsTr("That preset no longer exists.")
        case "exported": return qsTr("Preset exported: %1").arg(name)
        case "exportFailed": return qsTr("The preset couldn't be exported. Choose a writable file.")
        case "imported": return qsTr("Preset imported: %1").arg(name)
        case "tooLarge": return qsTr("That file is too large to be an edit preset.")
        case "notPreset": return qsTr("That file isn't a Photo Lab edit preset, or it was made by a newer Photo Lab.")
        case "invalid-file": return qsTr("That preset file is damaged or holds values Photo Lab can't use.")
        case "exists": return qsTr("A preset named %1 already exists. Delete it to import this one.").arg(name)
        default: return qsTr("The edit presets couldn't be saved.")
        }
    }

    function save() {
        const name = presetName.text
        const result = backend.saveEditPreset(name, groupChoice.chosen)
        status.text = message(result, name)
        if (result === "saved")
            presetName.text = ""
    }

    function apply(name) {
        const changed = forCurrent ? backend.applyEditPresetToCurrent(name) : backend.applyEditPreset(name, keys)
        if (changed < 0) {
            status.text = !backend.editPresetsReadable ? message("unreadable", name)
                : backend.catalogTransfer ? qsTr("Photo Lab is working on the catalog. Apply the preset when it finishes.")
                : message("missing", name)
            return
        }
        close()
        presetApplied(changed)
    }

    // The name is passed in: deleting rebuilds the list, so a row's data is gone once it returns.
    function remove(name) {
        status.text = message(backend.deleteEditPreset(name), name)
    }

    Connections {
        target: backend
        function onEditPresetFileFinished(result, name) {
            status.text = presets.message(result === "invalid" ? "invalid-file" : result, name)
        }
    }

    implicitWidth: 460
    title: forCurrent ? qsTr("Edit presets") : qsTr("Apply a preset (%1)").arg(keys.length)
    footer: DialogButtonBox {
        alignment: Qt.AlignRight
        LayoutMirroring.enabled: presets.rightToLeft
        LayoutMirroring.childrenInherit: true
        ActionButton {
            objectName: "importEditPreset"
            text: qsTr("Import…")
            onClicked: backend.chooseEditPresetImport()
        }
        ActionButton { text: qsTr("Close"); onClicked: presets.close() }
    }
    contentItem: ColumnLayout {
        LayoutMirroring.enabled: presets.rightToLeft
        LayoutMirroring.childrenInherit: true
        spacing: 8

        Label {
            visible: backend.editPresets.length === 0
            text: qsTr("No edit presets yet.")
            opacity: 0.7
        }
        ListView {
            id: list
            objectName: "editPresetList"
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(contentHeight, 220)
            visible: count > 0
            clip: true
            model: backend.editPresets
            spacing: 4
            delegate: RowLayout {
                required property var modelData
                required property int index
                width: ListView.view.width
                Label {
                    Layout.fillWidth: true
                    text: modelData.name
                    elide: Text.ElideRight
                    textFormat: Text.PlainText
                }
                ActionButton {
                    objectName: "applyEditPreset_" + index
                    text: qsTr("Apply")
                    highlighted: true
                    enabled: !backend.catalogTransfer
                    Accessible.name: qsTr("Apply %1").arg(modelData.name)
                    onClicked: presets.apply(modelData.name)
                }
                ActionButton {
                    objectName: "exportEditPreset_" + index
                    text: qsTr("Export…")
                    Accessible.name: qsTr("Export %1").arg(modelData.name)
                    onClicked: backend.chooseEditPresetExport(modelData.name)
                }
                ActionButton {
                    objectName: "deleteEditPreset_" + index
                    text: qsTr("Delete")
                    Accessible.name: qsTr("Delete %1").arg(modelData.name)
                    onClicked: presets.remove(modelData.name)
                }
            }
        }

        ColumnLayout {
            visible: presets.forCurrent
            Layout.fillWidth: true
            spacing: 4
            Label {
                text: qsTr("Save the open photo's settings as a preset")
                font.weight: Font.DemiBold
            }
            SettingsGroups {
                id: groupChoice
                namePrefix: "presetGroup_"
                forPresets: true
            }
            RowLayout {
                Layout.fillWidth: true
                TextField {
                    id: presetName
                    objectName: "editPresetName"
                    Layout.fillWidth: true
                    maximumLength: 64
                    placeholderText: qsTr("Preset name")
                    Accessible.name: qsTr("Preset name")
                    Keys.onReturnPressed: presets.save()
                    Keys.onEnterPressed: presets.save()
                }
                ActionButton {
                    objectName: "saveEditPreset"
                    text: qsTr("Save preset")
                    enabled: presetName.text.trim().length > 0 && groupChoice.chosen.length > 0
                    onClicked: presets.save()
                }
            }
        }

        Label {
            id: status
            objectName: "editPresetStatus"
            Layout.fillWidth: true
            visible: text.length > 0
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            Accessible.role: Accessible.StaticText
            Accessible.name: text
        }
    }
}
