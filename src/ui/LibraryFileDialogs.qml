import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Renaming photos, moving them to the trash, and creating, renaming, and moving the library's
// folders (issue #232). Each dialog shows why the backend refused, and closes once it started.
Item {
    id: files
    required property var editor
    // A dialog closed: the library takes the keyboard back.
    signal closed()
    readonly property bool dialogOpen: renameDialog.visible || deleteDialog.visible ||
        folderNameDialog.visible || moveFolderDialog.visible

    function openRename(key, name) {
        renameDialog.key = key
        renameDialog.original = name
        renameDialog.error = ""
        renameDialog.open()
    }

    function openDelete(keys) {
        deleteDialog.plan = files.editor.deletePlan(keys)
        deleteDialog.open()
    }

    function openNewFolder(parent) {
        folderNameDialog.creating = true
        folderNameDialog.folder = parent
        folderNameDialog.error = ""
        folderNameDialog.open()
    }

    function openRenameFolder(folder) {
        folderNameDialog.creating = false
        folderNameDialog.folder = folder
        folderNameDialog.error = ""
        folderNameDialog.open()
    }

    function openMoveFolder(folder) {
        moveFolderDialog.folder = folder
        moveFolderDialog.targets = files.editor.folderMoveTargets(folder)
        moveFolderDialog.error = ""
        moveFolderDialog.open()
    }

    function fileName(path) {
        return path.substring(path.lastIndexOf("/") + 1)
    }

    AppDialog {
        id: renameDialog
        objectName: "renamePhotoDialog"
        title: qsTr("Rename photo")
        property string key: ""
        property string original: ""
        property string error: ""
        standardButtons: Dialog.Cancel
        onOpened: {
            renameField.text = original
            // The name without its extension is chosen, as the extension has to stay.
            const dot = original.lastIndexOf(".")
            renameField.select(0, dot > 0 ? dot : original.length)
            renameField.forceActiveFocus()
        }
        onClosed: files.closed()
        function confirm() {
            error = files.editor.renamePhoto(key, renameField.text)
            if (error === "")
                close()
        }
        ColumnLayout {
            width: parent.width
            Label {
                Layout.fillWidth: true
                Layout.maximumWidth: 420
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
                text: qsTr("Rename “%1” on disk. Its sidecar is renamed with it, and its edits, history, and albums stay.")
                    .arg(renameDialog.original)
            }
            AppTextField {
                id: renameField
                objectName: "renamePhotoName"
                Layout.fillWidth: true
                Accessible.name: qsTr("New file name")
                onAccepted: renameDialog.confirm()
            }
            Label {
                objectName: "renamePhotoError"
                Layout.fillWidth: true
                Layout.maximumWidth: 420
                visible: text.length > 0
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
                text: renameDialog.error
            }
            ActionButton {
                objectName: "confirmRenamePhoto"
                Layout.alignment: Qt.AlignRight
                text: qsTr("Rename")
                highlighted: true
                enabled: renameField.text.length > 0 && files.editor.canBackupCatalog
                onClicked: renameDialog.confirm()
            }
        }
    }

    AppDialog {
        id: deleteDialog
        objectName: "deletePhotosDialog"
        title: qsTr("Move to trash")
        property var plan: ({})
        readonly property var names: plan.names ?? []
        readonly property var sidecars: plan.sidecars ?? []
        standardButtons: Dialog.Cancel
        onClosed: files.closed()
        // Moves exactly the files shown. If they changed, it shows the new plan and why, from the top, and
        // needs a new confirmation: not the second click of a double-click, nor a key still held down.
        function confirm() {
            const next = files.editor.deletePhotos(plan)
            if (next.error === undefined) {
                close()
                return
            }
            newPlanPause.restart()
            confirmDelete.focus = false
            plan = next
            deleteBody.contentY = 0
        }
        Timer {
            id: newPlanPause
            interval: Application.styleHints.mouseDoubleClickInterval
        }
        width: 480
        height: fittedHeight
        contentItem: DialogBody {
            id: deleteBody
            Label {
                objectName: "deletePhotosNotice"
                Layout.fillWidth: true
                visible: text.length > 0
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
                color: theme.accent
                text: deleteDialog.plan.error ? "" : deleteDialog.plan.notice ?? ""
                Accessible.role: Accessible.AlertMessage
                Accessible.name: text
            }
            Label {
                objectName: "deletePhotosText"
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
                text: deleteDialog.plan.error
                    ? deleteDialog.plan.error
                    : [deleteDialog.names.length === 1
                           ? qsTr("Move “%1” to the trash?").arg(deleteDialog.names[0])
                           : qsTr("Move these %1 photos to the trash: %2?").arg(deleteDialog.names.length)
                                 .arg(deleteDialog.names.map(name => "“" + name + "”").join(", ")),
                       deleteDialog.sidecars.length === 0
                           ? ""
                           : deleteDialog.sidecars.length === 1
                           ? qsTr("The sidecar “%1” goes too.").arg(deleteDialog.sidecars[0])
                           : qsTr("These %1 sidecars go too: %2.").arg(deleteDialog.sidecars.length)
                                 .arg(deleteDialog.sidecars.map(name => "“" + name + "”").join(", ")),
                       deleteDialog.names.length === 1
                           ? qsTr("The photo leaves the catalog with its edits.")
                           : qsTr("The photos leave the catalog with their edits."),
                       deleteDialog.names.length + deleteDialog.sidecars.length === 1
                           ? qsTr("The desktop trash brings back only the file.")
                           : qsTr("The desktop trash brings back only the files."),
                       qsTr("Edits, and ratings or keywords that aren't in a sidecar, come back only with Undo, until the catalog is closed.")]
                          .filter(line => line.length > 0).join(" ")
            }
            ActionButton {
                id: confirmDelete
                objectName: "confirmDeletePhotos"
                Layout.alignment: Qt.AlignRight
                text: qsTr("Move to trash")
                highlighted: true
                visible: !deleteDialog.plan.error
                enabled: files.editor.canBackupCatalog && !newPlanPause.running
                onClicked: deleteDialog.confirm()
            }
        }
    }

    AppDialog {
        id: folderNameDialog
        objectName: "folderNameDialog"
        property bool creating: true
        property string folder: ""
        property string error: ""
        title: creating ? qsTr("New folder") : qsTr("Rename folder")
        standardButtons: Dialog.Cancel
        onOpened: {
            folderField.text = creating ? "" : files.fileName(folder)
            folderField.selectAll()
            folderField.forceActiveFocus()
        }
        onClosed: files.closed()
        function confirm() {
            error = creating ? files.editor.createFolder(folder, folderField.text)
                             : files.editor.renameFolder(folder, folderField.text)
            if (error === "")
                close()
        }
        ColumnLayout {
            width: parent.width
            Label {
                Layout.fillWidth: true
                Layout.maximumWidth: 420
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
                text: folderNameDialog.creating
                    ? qsTr("Create a folder in “%1”.").arg(folderNameDialog.folder)
                    : qsTr("Rename “%1” on disk. Its photos and sidecars stay in it, keeping their edits.")
                          .arg(folderNameDialog.folder)
            }
            AppTextField {
                id: folderField
                objectName: "folderName"
                Layout.fillWidth: true
                Accessible.name: qsTr("Folder name")
                onAccepted: folderNameDialog.confirm()
            }
            Label {
                objectName: "folderNameError"
                Layout.fillWidth: true
                Layout.maximumWidth: 420
                visible: text.length > 0
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
                text: folderNameDialog.error
            }
            ActionButton {
                objectName: "confirmFolderName"
                Layout.alignment: Qt.AlignRight
                text: folderNameDialog.creating ? qsTr("Create") : qsTr("Rename")
                highlighted: true
                enabled: folderField.text.length > 0
                onClicked: folderNameDialog.confirm()
            }
        }
    }

    AppDialog {
        id: moveFolderDialog
        objectName: "moveFolderDialog"
        title: qsTr("Move folder")
        property string folder: ""
        property var targets: []
        property string error: ""
        standardButtons: Dialog.Cancel
        onClosed: files.closed()
        ColumnLayout {
            width: parent.width
            Label {
                Layout.fillWidth: true
                Layout.maximumWidth: 420
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
                text: moveFolderDialog.targets.length > 0
                    ? qsTr("Move “%1”, with its photos and sidecars, into:").arg(moveFolderDialog.folder)
                    : qsTr("There is no other folder to move “%1” into. Create one first.").arg(moveFolderDialog.folder)
            }
            AppComboBox {
                id: moveTarget
                objectName: "moveFolderTarget"
                Layout.fillWidth: true
                Layout.minimumWidth: 300
                visible: moveFolderDialog.targets.length > 0
                Accessible.name: qsTr("Destination folder")
                model: moveFolderDialog.targets
            }
            Label {
                objectName: "moveFolderError"
                Layout.fillWidth: true
                Layout.maximumWidth: 420
                visible: text.length > 0
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
                text: moveFolderDialog.error
            }
            ActionButton {
                objectName: "confirmMoveFolder"
                Layout.alignment: Qt.AlignRight
                text: qsTr("Move")
                highlighted: true
                enabled: moveFolderDialog.targets.length > 0
                onClicked: {
                    moveFolderDialog.error = files.editor.moveFolder(moveFolderDialog.folder, moveTarget.currentText)
                    if (moveFolderDialog.error === "")
                        moveFolderDialog.close()
                }
            }
        }
    }
}
