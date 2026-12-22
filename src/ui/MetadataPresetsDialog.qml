import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Metadata presets (issue #235): apply one to the shown photo or the marked photos, delete it, or
// save chosen fields of the shown photo as one. A preset sets only the fields it holds, an empty one
// by clearing it. Applying isn't part of the undo history, like any metadata edit.
AppDialog {
    id: presets

    // The photos to apply a preset to; empty applies to the shown photo, where saving is offered too.
    property var keys: []
    readonly property bool forCurrent: keys.length === 0
    readonly property var metadata: backend.selected >= 0 ? backend.metadata : ({})
    // The fields a preset may hold, in the Info tab's order, with their names there.
    readonly property var fieldKeys: backend.metadataPresetFieldKeys()
    readonly property var labels: ({
        title: qsTr("Title"), caption: qsTr("Caption"), creator: qsTr("Creator"), copyright: qsTr("Copyright"),
        headline: qsTr("Headline"), sublocation: qsTr("Sublocation"), city: qsTr("City"),
        state: qsTr("State or province"), country: qsTr("Country"), jobId: qsTr("Job identifier"),
        instructions: qsTr("Instructions"), credit: qsTr("Credit line"), source: qsTr("Source"),
        usageTerms: qsTr("Usage terms"), contactAddress: qsTr("Contact address"), contactCity: qsTr("Contact city"),
        contactRegion: qsTr("Contact state or province"), contactPostalCode: qsTr("Contact postal code"),
        contactCountry: qsTr("Contact country"), contactPhone: qsTr("Contact phone"),
        contactEmail: qsTr("Contact email"), contactWebsite: qsTr("Contact website")
    })
    // The fields chosen for saving, by key.
    property var chosen: ({})

    // A preset was applied: changed is how many photos it changed.
    signal presetApplied(int changed)

    function openFor(targets) {
        keys = targets
        backend.reloadMetadataPresets()
        presetName.text = ""
        // The shown photo's filled-in fields, to start with.
        const start = {}
        for (const key of fieldKeys)
            start[key] = (metadata[key] ?? "") !== ""
        chosen = start
        status.text = backend.metadataPresetsReadable ? ""
            : qsTr("The metadata presets file can't be read. Fix or remove it to save presets.")
        open()
    }

    function choose(key, on) {
        const next = Object.assign({}, chosen)
        next[key] = on
        chosen = next
    }
    readonly property int chosenCount: fieldKeys.filter(key => chosen[key]).length

    function message(result) {
        switch (result) {
        case "saved": return qsTr("Preset saved.")
        case "deleted": return qsTr("Preset deleted.")
        case "invalidName": return qsTr("Name the preset with 1 to 64 characters.")
        case "invalid": return qsTr("Choose at least one field.")
        case "unreadable": return qsTr("The metadata presets file can't be read, so it was left unchanged.")
        case "missing": return qsTr("That preset no longer exists.")
        default: return qsTr("The metadata presets couldn't be saved.")
        }
    }

    function save() {
        const fields = {}
        for (const key of fieldKeys) {
            if (chosen[key])
                fields[key] = metadata[key] ?? ""
        }
        const result = backend.saveMetadataPreset(presetName.text, fields)
        status.text = message(result)
        if (result === "saved")
            presetName.text = ""
    }

    function apply(name) {
        const targets = forCurrent ? [metadata.photo ?? ""] : keys
        const changed = backend.applyMetadataPreset(name, targets)
        if (changed < 0) {
            status.text = !backend.metadataPresetsReadable ? message("unreadable")
                : backend.catalogTransfer || !backend.catalogEnabled
                ? qsTr("The catalog can't be changed right now. Apply the preset later.")
                : message("missing")
            return
        }
        close()
        presetApplied(changed)
    }

    // The name is passed in: deleting rebuilds the list, so a row's data is gone once it returns.
    function remove(name) {
        status.text = message(backend.deleteMetadataPreset(name))
    }

    // What a preset sets, as the field names, an empty one marked as cleared.
    function summary(fields) {
        return fieldKeys.filter(key => fields[key] !== undefined)
            .map(key => fields[key] === "" ? qsTr("%1 (cleared)").arg(labels[key]) : labels[key]).join(", ")
    }

    implicitWidth: 520
    title: forCurrent ? qsTr("Metadata presets") : qsTr("Apply a metadata preset (%1)").arg(keys.length)
    footer: DialogButtons {
        ActionButton { text: qsTr("Close"); onClicked: presets.close() }
    }
    contentItem: ColumnLayout {
        spacing: 8

        Label {
            visible: backend.metadataPresets.length === 0
            text: qsTr("No metadata presets yet.")
            color: theme.text.secondary
        }
        ListView {
            objectName: "metadataPresetList"
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(contentHeight, 200)
            visible: count > 0
            clip: true
            model: backend.metadataPresets
            spacing: 4
            delegate: RowLayout {
                required property var modelData
                required property int index
                width: ListView.view.width
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 0
                    Label {
                        Layout.fillWidth: true
                        text: modelData.name
                        elide: Text.ElideRight
                        textFormat: Text.PlainText
                    }
                    Label {
                        Layout.fillWidth: true
                        text: presets.summary(modelData.fields)
                        elide: Text.ElideRight
                        textFormat: Text.PlainText
                        color: theme.text.secondary
                        font.pixelSize: theme.fontSize.caption
                    }
                }
                ActionButton {
                    objectName: "applyMetadataPreset_" + index
                    text: qsTr("Apply")
                    highlighted: true
                    enabled: !backend.catalogTransfer && (!presets.forCurrent || backend.selected >= 0)
                    Accessible.name: qsTr("Apply %1").arg(modelData.name)
                    onClicked: presets.apply(modelData.name)
                }
                ActionButton {
                    objectName: "deleteMetadataPreset_" + index
                    text: qsTr("Delete")
                    Accessible.name: qsTr("Delete %1").arg(modelData.name)
                    onClicked: presets.remove(modelData.name)
                }
            }
        }

        ColumnLayout {
            visible: presets.forCurrent && backend.selected >= 0
            Layout.fillWidth: true
            spacing: 4
            Label {
                text: qsTr("Save fields of the shown photo as a preset")
                font.weight: theme.fontWeight.strong
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: theme.text.secondary
                text: qsTr("A chosen field that is empty clears that field when the preset is applied; fields not chosen are left alone.")
            }
            ScrollView {
                id: fieldScroll
                Layout.fillWidth: true
                Layout.preferredHeight: 180
                clip: true
                ScrollBar.vertical: AppScrollBar {
                    parent: fieldScroll
                    x: fieldScroll.width - width
                    y: fieldScroll.topPadding
                    height: fieldScroll.availableHeight
                }
                GridLayout {
                    width: parent.width
                    columns: 2
                    columnSpacing: 8
                    rowSpacing: 0
                    Repeater {
                        model: presets.fieldKeys
                        delegate: AppCheckBox {
                            required property string modelData
                            objectName: "metadataPresetField_" + modelData
                            text: presets.labels[modelData] ?? modelData
                            checked: presets.chosen[modelData] === true
                            onToggled: presets.choose(modelData, checked)
                        }
                    }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                AppTextField {
                    id: presetName
                    objectName: "metadataPresetName"
                    Layout.fillWidth: true
                    maximumLength: 64
                    placeholderText: qsTr("Preset name")
                    Accessible.name: qsTr("Preset name")
                    Keys.onReturnPressed: presets.save()
                    Keys.onEnterPressed: presets.save()
                }
                ActionButton {
                    objectName: "saveMetadataPreset"
                    text: qsTr("Save preset")
                    enabled: presetName.text.trim().length > 0 && presets.chosenCount > 0
                    onClicked: presets.save()
                }
            }
        }

        Label {
            id: status
            objectName: "metadataPresetStatus"
            Layout.fillWidth: true
            visible: text.length > 0
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            Accessible.role: Accessible.StaticText
            Accessible.name: text
        }
    }
}
