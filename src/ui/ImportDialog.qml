import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Confirms picked files or a scanned folder, referenced in place or copied to a folder.
AppDialog {
    id: importDialog
    objectName: "importSelectionDialog"
    implicitWidth: 460
    title: qsTr("Import photos")
    closePolicy: Popup.CloseOnEscape
    property var selectedUrls: []
    property var folderFiles: []
    property var excludedRows: ({})
    property string destination: ""
    property string pickerError: ""
    readonly property bool copyMode: importMode.currentIndex === 1
    // The edit preset each new photo gets (issue #15), or "" for none; kept for the session.
    property string presetName: ""
    // The metadata preset each new photo gets (issue #235), or "" for none; kept for the session.
    property string metadataPresetName: ""
    readonly property int selectionCount: folderFiles.length > 0
        ? folderFiles.length - Object.keys(excludedRows).length : selectedUrls.length
    // Copies named by a file name template, as export names files, and placed in date folders (issue #240).
    readonly property bool renaming: copyMode && importRename.checked
    readonly property string nameTemplate: renaming ? importNameTemplate.text : ""
    readonly property bool dateFolders: copyMode && importDateFolders.checked
    readonly property bool templateValid: !renaming || backend.isValidExportNameTemplate(importNameTemplate.text)
    // How many names the preview shows; they are the import's own first names.
    readonly property int previewCount: 3
    // The prefix the import passes: kept with date folders, unused with a template.
    readonly property string prefix: renaming ? "" : importPrefix.text
    readonly property var previewNames: copyMode && (renaming || dateFolders) && templateValid && destination.length > 0
        && importPrefix.acceptableInput
        ? backend.copyImportNames(chosenUrls(), destination, nameTemplate, dateFolders, metadataPresetName, previewCount,
                                  prefix)
        : []

    function chosenUrls() {
        return folderFiles.length > 0
            ? folderFiles.filter((file, index) => !excludedRows[index]).map(file => file.url)
            : selectedUrls
    }

    signal chooseDestination()

    function setIncluded(row, included) {
        const exclusions = Object.assign({}, excludedRows)
        if (included)
            delete exclusions[row]
        else
            exclusions[row] = true
        excludedRows = exclusions
    }

    onClosed: {
        selectedUrls = []
        folderFiles = []
        excludedRows = ({})
        destination = ""
        importPrefix.text = ""
        importRename.checked = false
        importNameTemplate.text = "{date}-{name}"
        importDateFolders.checked = false
        importMode.currentIndex = 0
    }
    footer: DialogButtons {
        ActionButton { text: qsTr("Cancel"); onClicked: importDialog.reject() }
        ActionButton {
            objectName: "confirmImport"
            text: qsTr("Import")
            highlighted: true
            enabled: !backend.busy && importDialog.selectionCount > 0 &&
                     (!importDialog.copyMode || (importDialog.destination.length > 0 && importPrefix.acceptableInput
                                                 && importDialog.templateValid))
            onClicked: importDialog.startImport()
        }
    }
    // Starts the import and closes, unless the chosen preset is gone: then it stays open to say so.
    function startImport() {
        const urls = chosenUrls()
        const started = copyMode
            ? backend.importCopies(urls, destination, prefix, presetName, metadataPresetName,
                                   nameTemplate, dateFolders)
            : backend.importPhotos(urls, presetName, metadataPresetName)
        if (!started) {
            // Either chosen preset may be gone; each missing one is unchosen and named.
            const named = (presets, name) => presets.some(preset => preset.name.toLowerCase() === name.toLowerCase())
            const messages = []
            if (presetName !== "" && !named(backend.editPresets, presetName)) {
                messages.push(backend.editPresetsReadable
                    ? qsTr("That preset no longer exists. Choose another, or None.")
                    : qsTr("The edit presets file can't be read. Fix it, or import with None."))
                presetName = ""
            }
            if (metadataPresetName !== "" && !named(backend.metadataPresets, metadataPresetName)) {
                messages.push(backend.metadataPresetsReadable
                    ? qsTr("That metadata preset no longer exists. Choose another, or None.")
                    : qsTr("The metadata presets file can't be read. Fix it, or import with None."))
                metadataPresetName = ""
            }
            presetMissing.text = messages.join(" ")
            presetMissing.visible = true
            return
        }
        accept()
    }
    onAboutToShow: {
        backend.reloadEditPresets()
        backend.reloadMetadataPresets()
        presetMissing.visible = false
        // A preset deleted since the last import is no longer chosen; one that's there is named as stored,
        // so the menu shows exactly the preset the import will apply.
        if (presetName !== "") {
            const found = backend.editPresets.find(preset => preset.name.toLowerCase() === presetName.toLowerCase())
            presetName = found ? found.name : ""
        }
        if (metadataPresetName !== "") {
            const found = backend.metadataPresets.find(
                preset => preset.name.toLowerCase() === metadataPresetName.toLowerCase())
            metadataPresetName = found ? found.name : ""
        }
    }
    height: fittedHeight
    contentItem: DialogBody {

        AppComboBox {
            id: importMode
            objectName: "importMode"
            Layout.fillWidth: true
            Accessible.name: qsTr("Import mode")
            model: [qsTr("Reference in place"), qsTr("Copy to folder")]
        }

        RowLayout {
            Layout.fillWidth: true
            visible: backend.editPresets.length > 0 || importDialog.presetName !== ""
            Label { text: qsTr("Apply preset") }
            AppComboBox {
                id: importPreset
                objectName: "importPreset"
                Layout.fillWidth: true
                Accessible.name: qsTr("Apply preset")
                model: [qsTr("None")].concat(backend.editPresets.map(preset => preset.name))
                currentIndex: importDialog.presetName === "" ? 0
                    : Math.max(0, backend.editPresets.findIndex(preset => preset.name === importDialog.presetName) + 1)
                onActivated: function(index) {
                    importDialog.presetName = index === 0 ? "" : backend.editPresets[index - 1].name
                    presetMissing.visible = false
                }
            }
        }
        RowLayout {
            Layout.fillWidth: true
            visible: backend.metadataPresets.length > 0 || importDialog.metadataPresetName !== ""
            Label { text: qsTr("Apply metadata") }
            AppComboBox {
                objectName: "importMetadataPreset"
                Layout.fillWidth: true
                Accessible.name: qsTr("Apply metadata preset")
                model: [qsTr("None")].concat(backend.metadataPresets.map(preset => preset.name))
                currentIndex: importDialog.metadataPresetName === "" ? 0
                    : Math.max(0, backend.metadataPresets.findIndex(
                          preset => preset.name === importDialog.metadataPresetName) + 1)
                onActivated: function(index) {
                    importDialog.metadataPresetName = index === 0 ? "" : backend.metadataPresets[index - 1].name
                    presetMissing.visible = false
                }
            }
        }
        Label {
            id: presetMissing
            objectName: "importPresetMissing"
            Layout.fillWidth: true
            visible: false
            wrapMode: Text.Wrap
        }

        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: importDialog.copyMode
                ? qsTr("Copy %1 selected files into the chosen folder?").arg(importDialog.selectionCount)
                : qsTr("Add %1 selected files to the catalog? The originals will stay in their current folders.")
                    .arg(importDialog.selectionCount)
        }

        ListView {
            objectName: "folderImportFiles"
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(190, contentHeight)
            visible: importDialog.folderFiles.length > 0
            clip: true
            model: importDialog.folderFiles
            ScrollBar.vertical: AppScrollBar {}
            delegate: AppCheckBox {
                required property var modelData
                required property int index
                width: ListView.view.width
                text: modelData.name
                checked: !importDialog.excludedRows[index]
                onToggled: importDialog.setIncluded(index, checked)
            }
        }

        AppTextField {
            id: importPrefix
            objectName: "importPrefix"
            Layout.fillWidth: true
            visible: importDialog.copyMode && !importDialog.renaming
            placeholderText: qsTr("Filename prefix (optional)")
            Accessible.name: placeholderText
            validator: RegularExpressionValidator { regularExpression: /^[^/\\]*$/ }
        }

        AppCheckBox {
            id: importRename
            objectName: "importRename"
            visible: importDialog.copyMode
            text: qsTr("Rename copies with a template")
            Accessible.name: text
        }
        AppTextField {
            id: importNameTemplate
            objectName: "importNameTemplate"
            Layout.fillWidth: true
            visible: importDialog.renaming
            text: "{date}-{name}"
            placeholderText: qsTr("File name template")
            Accessible.name: qsTr("File name template")
            Accessible.description: qsTr("Tokens: {name}, {date}, {time}, {title}, {counter}")
        }
        Label {
            Layout.fillWidth: true
            visible: importDialog.renaming
            wrapMode: Text.Wrap
            color: theme.text.secondary
            text: importDialog.templateValid
                ? qsTr("Tokens: {name}, {date}, {time}, {title}, {counter}. Existing files are never replaced.")
                : qsTr("Use only {name}, {date}, {time}, {title}, and {counter}, without /.")
        }
        AppCheckBox {
            id: importDateFolders
            objectName: "importDateFolders"
            visible: importDialog.copyMode
            text: qsTr("Put copies in date folders, such as 2026/2026-12-16")
            Accessible.name: text
            Accessible.description: qsTr("By capture date; photos without one go in a folder named undated.")
        }
        Label {
            objectName: "importNamePreview"
            Layout.fillWidth: true
            visible: importDialog.copyMode && (importDialog.renaming || importDialog.dateFolders) && importDialog.templateValid
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
            color: theme.text.secondary
            text: importDialog.destination.length === 0
                ? qsTr("Choose a destination folder to preview the names.")
                : importDialog.previewNames.length === 0 ? ""
                : qsTr("Copies will be named:") + "\n" + importDialog.previewNames.join("\n")
                  + (importDialog.selectionCount > importDialog.previewNames.length ? "\n…" : "")
        }

        ActionButton {
            objectName: "chooseImportDestination"
            visible: importDialog.copyMode
            text: qsTr("Choose a destination folder")
            onClicked: importDialog.chooseDestination()
        }

        Label {
            Layout.fillWidth: true
            visible: importDialog.copyMode && importDialog.destination.length > 0
            text: importDialog.destination
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
        }

        Label {
            Layout.fillWidth: true
            visible: importDialog.copyMode && importDialog.pickerError.length > 0
            text: importDialog.pickerError
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
        }
    }
}
