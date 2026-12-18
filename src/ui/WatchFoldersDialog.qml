import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Watch folders (issue #240): folders kept in the catalog whose new photos are imported while Photo Lab
// is open, by reference or as copies, with the copy naming and the presets chosen here.
AppDialog {
    id: watchDialog
    objectName: "watchFoldersDialog"
    implicitWidth: 460
    title: qsTr("Watch folders")
    closePolicy: Popup.CloseOnEscape
    // The folder and copy destination being chosen for a new watch.
    property string folder: ""
    property string destination: ""
    property string editPreset: ""
    property string metadataPreset: ""
    property string message: ""
    readonly property bool copyMode: watchMode.currentIndex === 1
    readonly property bool templateValid: !watchRename.checked || backend.isValidExportNameTemplate(watchTemplate.text)

    function stateText(state) {
        return state === "missing" ? qsTr("The folder can't be read.")
            : state === "destinationMissing" ? qsTr("The copy folder can't be written.")
            : state === "presetMissing" ? qsTr("A chosen preset no longer exists.")
            : ""
    }
    function reasonText(reason) {
        return {
            catalog: qsTr("Watch folders need an open catalog that can be saved."),
            folder: qsTr("Choose a readable folder to watch."),
            duplicate: qsTr("That folder is already watched."),
            destination: qsTr("Choose a writable folder for the copies, other than the watched folder."),
            template: qsTr("Use only {name}, {date}, {time}, {title}, and {counter}, without /."),
            editPreset: qsTr("That preset no longer exists. Choose another, or None."),
            metadataPreset: qsTr("That metadata preset no longer exists. Choose another, or None.")
        }[reason] || ""
    }
    function add() {
        const result = backend.addWatchFolder(folder, copyMode, copyMode ? destination : "",
                                              copyMode && watchRename.checked ? watchTemplate.text : "",
                                              copyMode && watchDateFolders.checked, editPreset, metadataPreset)
        const reason = reasonText(result)
        if (reason.length > 0) {
            message = reason
            return
        }
        message = qsTr("Watching %1. New photos will be imported while Photo Lab is open.").arg(folder)
        folder = ""
    }
    // Called from a list delegate with values copied out of modelData: removing the watch rebuilds
    // backend.watchFolders synchronously and destroys that delegate, so it can't finish the work itself.
    function remove(id, path) {
        if (backend.removeWatchFolder(id))
            message = qsTr("Stopped watching %1.").arg(path)
    }

    onAboutToShow: {
        backend.reloadEditPresets()
        backend.reloadMetadataPresets()
        message = ""
    }
    onClosed: {
        folder = ""
        destination = ""
        editPreset = ""
        metadataPreset = ""
        watchMode.currentIndex = 0
        watchRename.checked = false
        watchTemplate.text = "{date}-{name}"
        watchDateFolders.checked = false
    }
    footer: DialogButtonBox {
        alignment: Qt.AlignRight
        ActionButton { text: qsTr("Close"); onClicked: watchDialog.close() }
    }

    height: fittedHeight
    contentItem: DialogBody {
        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: backend.watchFolders.length === 0
                ? qsTr("No folders are watched. Photos that appear in a watched folder are imported while Photo Lab is open.")
                : qsTr("Photos that appear in these folders are imported while Photo Lab is open.")
        }
        ListView {
            objectName: "watchFolderList"
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(180, contentHeight)
            visible: backend.watchFolders.length > 0
            clip: true
            model: backend.watchFolders
            ScrollBar.vertical: ScrollBar {}
            delegate: RowLayout {
                required property var modelData
                width: ListView.view.width
                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WrapAnywhere
                    textFormat: Text.PlainText
                    text: [modelData.path,
                           modelData.copy ? qsTr("Copy to %1").arg(modelData.destination) : qsTr("Reference in place"),
                           modelData.copy && modelData.nameTemplate ? qsTr("Named %1").arg(modelData.nameTemplate) : "",
                           modelData.copy && modelData.dateFolders ? qsTr("In date folders") : "",
                           modelData.editPreset ? qsTr("Preset: %1").arg(modelData.editPreset) : "",
                           modelData.metadataPreset ? qsTr("Metadata: %1").arg(modelData.metadataPreset) : "",
                           watchDialog.stateText(modelData.state)]
                        .filter(line => line.length > 0).join("\n")
                }
                ActionButton {
                    objectName: "removeWatchFolder"
                    text: qsTr("Remove")
                    Accessible.name: qsTr("Stop watching %1").arg(modelData.path)
                    onClicked: watchDialog.remove(modelData.id, modelData.path)
                }
            }
        }

        Label { text: qsTr("Add a watch folder"); font.weight: Font.DemiBold }
        ActionButton {
            objectName: "chooseWatchFolder"
            text: qsTr("Choose a folder to watch")
            onClicked: backend.chooseWatchFolder()
        }
        Label {
            Layout.fillWidth: true
            visible: watchDialog.folder.length > 0
            text: watchDialog.folder
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
        }
        ComboBox {
            id: watchMode
            objectName: "watchMode"
            Layout.fillWidth: true
            Accessible.name: qsTr("Import mode")
            model: [qsTr("Reference in place"), qsTr("Copy to folder")]
        }
        ActionButton {
            objectName: "chooseWatchDestination"
            visible: watchDialog.copyMode
            text: qsTr("Choose a destination folder")
            onClicked: backend.chooseImportDestination()
        }
        Label {
            Layout.fillWidth: true
            visible: watchDialog.copyMode && watchDialog.destination.length > 0
            text: watchDialog.destination
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
        }
        CheckBox {
            id: watchRename
            objectName: "watchRename"
            visible: watchDialog.copyMode
            text: qsTr("Rename copies with a template")
        }
        TextField {
            id: watchTemplate
            objectName: "watchNameTemplate"
            Layout.fillWidth: true
            visible: watchDialog.copyMode && watchRename.checked
            text: "{date}-{name}"
            Accessible.name: qsTr("File name template")
            Accessible.description: qsTr("Tokens: {name}, {date}, {time}, {title}, {counter}")
        }
        CheckBox {
            id: watchDateFolders
            objectName: "watchDateFolders"
            visible: watchDialog.copyMode
            text: qsTr("Put copies in date folders, such as 2026/2026-12-16")
        }
        RowLayout {
            Layout.fillWidth: true
            visible: backend.editPresets.length > 0
            Label { text: qsTr("Apply preset") }
            ComboBox {
                objectName: "watchPreset"
                Layout.fillWidth: true
                Accessible.name: qsTr("Apply preset")
                model: [qsTr("None")].concat(backend.editPresets.map(preset => preset.name))
                currentIndex: Math.max(0, backend.editPresets.findIndex(preset => preset.name === watchDialog.editPreset) + 1)
                onActivated: function(index) {
                    watchDialog.editPreset = index === 0 ? "" : backend.editPresets[index - 1].name
                }
            }
        }
        RowLayout {
            Layout.fillWidth: true
            visible: backend.metadataPresets.length > 0
            Label { text: qsTr("Apply metadata") }
            ComboBox {
                objectName: "watchMetadataPreset"
                Layout.fillWidth: true
                Accessible.name: qsTr("Apply metadata preset")
                model: [qsTr("None")].concat(backend.metadataPresets.map(preset => preset.name))
                currentIndex: Math.max(0, backend.metadataPresets.findIndex(
                                           preset => preset.name === watchDialog.metadataPreset) + 1)
                onActivated: function(index) {
                    watchDialog.metadataPreset = index === 0 ? "" : backend.metadataPresets[index - 1].name
                }
            }
        }
        ActionButton {
            objectName: "addWatchFolder"
            text: qsTr("Watch this folder")
            highlighted: true
            enabled: watchDialog.folder.length > 0 && watchDialog.templateValid &&
                     (!watchDialog.copyMode || watchDialog.destination.length > 0)
            onClicked: watchDialog.add()
        }
        Label {
            objectName: "watchFolderMessage"
            Layout.fillWidth: true
            visible: text.length > 0
            text: watchDialog.message
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
        }
    }
}
