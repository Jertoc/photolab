import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The open photo's snapshots, versions, and history (issue #16), as sections of Develop's left panel:
// its named snapshots, which can be saved, restored as a new undo step, renamed, and deleted; its
// virtual copies; and its undo history, newest first, where a step can be chosen as undo and redo
// would. All are saved in the catalog and survive a restart.
ColumnLayout {
    id: history
    property bool canEdit: false
    // Whether virtual copies can be made or removed now. canEditVersions notifies only with changed,
    // so the properties with their own signals come first: && stops reading, and listening, at the
    // first false one.
    readonly property bool versionsEditable: !backend.busy && !backend.catalogTransfer && !backend.batchExportActive
                                             && !backend.copyImportActive && !backend.sidecarWriting
                                             && backend.canEditVersions
    // The snapshot whose name is being edited, or -1.
    property int renaming: -1
    // The snapshot waiting for a second Delete press, or -1.
    property int confirmingDelete: -1
    property string status: ""
    readonly property bool snapshotsShown: visible && workspace.sections.snapshots
    // Read once for all the rows, and only while the section shows: a slider drag elsewhere changes the
    // current step on every tick.
    readonly property var steps: visible && workspace.sections.history ? backend.historySteps : []
    // Read once too; the rows are made per snapshot count, so a refresh doesn't rebuild them (and a
    // name being typed survives it).
    readonly property var snapshotList: snapshotsShown ? backend.snapshots : []
    // The open photo's other versions, to compare with (issue #16).
    readonly property var versionList: visible && workspace.sections.versions ? backend.versions : []
    // Whether a rename field has focus; set by the field itself.
    property bool renameFocused: false
    readonly property bool editingText: snapshotName.activeFocus || renameFocused
    spacing: 4

    function message(result, name) {
        switch (result) {
        case "saved": return qsTr("Saved the snapshot “%1”.").arg(name)
        case "renamed": return qsTr("Renamed the snapshot to “%1”.").arg(name)
        case "invalidName": return qsTr("Give the snapshot a name of up to 64 characters.")
        case "exists": return qsTr("This photo already has a snapshot with that name.")
        case "full": return qsTr("This photo has 100 snapshots. Delete one first.")
        case "missing": return qsTr("That snapshot no longer exists.")
        default: return qsTr("Open a photo first.")
        }
    }

    function save() {
        const name = snapshotName.text.trim()
        const result = backend.saveSnapshot(name)
        status = message(result, name)
        if (result === "saved")
            snapshotName.text = ""
    }

    function rename(index, name) {
        const result = backend.renameSnapshot(index, name.trim())
        status = message(result, name.trim())
        if (result === "renamed" || result === "missing")
            renaming = -1
    }

    function remove(index) {
        if (confirmingDelete !== index) {
            confirmingDelete = index
            return
        }
        const name = backend.snapshots[index]?.name ?? ""
        confirmingDelete = -1
        renaming = -1
        if (backend.deleteSnapshot(index))
            status = qsTr("Deleted the snapshot “%1”.").arg(name)
    }

    // The text for a history step: what it changed, from the editfields group labels.
    function stepText(index, groups) {
        if (index === 0)
            return qsTr("Start")
        const names = groups.map(label => qsTranslate("editfields", label))
        if (names.length === 0)
            return qsTr("Edit")
        if (names.length === 1)
            return names[0]
        if (names.length === 2)
            return qsTr("%1 and %2").arg(names[0]).arg(names[1])
        return qsTr("%1 and %2 more").arg(names[0]).arg(names.length - 1)
    }

    // Another photo has its own snapshots: nothing is left half-renamed or half-deleted.
    readonly property int photo: backend.selected
    onPhotoChanged: {
        renaming = -1
        confirmingDelete = -1
        status = ""
    }
    // Hiding the snapshots cancels a rename or a half-confirmed delete.
    onSnapshotsShownChanged: if (!snapshotsShown) {
        renaming = -1
        confirmingDelete = -1
    }

    // What the last action here did, whichever section it was in.
    Label {
        objectName: "snapshotStatus"
        Layout.fillWidth: true
        visible: history.status !== ""
        text: history.status
        wrapMode: Text.Wrap
        textFormat: Text.PlainText
        color: theme.text.secondary
    }
    PanelSection {
        sectionName: "snapshots"
        title: qsTr("Snapshots")
        RowLayout {
            Layout.fillWidth: true
            AppTextField {
                id: snapshotName
                objectName: "snapshotName"
                Layout.fillWidth: true
                maximumLength: 64
                enabled: history.canEdit
                placeholderText: qsTr("Snapshot name")
                Accessible.name: qsTr("Snapshot name")
                Keys.onReturnPressed: history.save()
                Keys.onEnterPressed: history.save()
            }
            ActionButton {
                objectName: "saveSnapshot"
                text: qsTr("Save")
                Accessible.name: qsTr("Save snapshot")
                enabled: history.canEdit && snapshotName.text.trim() !== ""
                onClicked: history.save()
            }
        }
        Label {
            visible: history.snapshotList.length === 0
            text: qsTr("No snapshots yet.")
            color: theme.text.secondary
        }
        Repeater {
            model: history.snapshotList.length
            delegate: ColumnLayout {
                id: snapshot
                required property int index
                readonly property var modelData: history.snapshotList[index] ?? ({name: ""})
                Layout.fillWidth: true
                spacing: 0
                Loader {
                    id: renameLoader
                    Layout.fillWidth: true
                    sourceComponent: history.renaming === snapshot.index ? renameField : nameLabel
                }
                Component {
                    id: nameLabel
                    Label {
                        text: snapshot.modelData.name
                        elide: Text.ElideRight
                        textFormat: Text.PlainText
                    }
                }
                Component {
                    id: renameField
                    AppTextField {
                        objectName: "renameSnapshotField_" + snapshot.index
                        maximumLength: 64
                        Accessible.name: qsTr("New name for %1").arg(snapshot.modelData.name)
                        // Set once, not bound, so a refresh never replaces what is typed.
                        Component.onCompleted: { text = snapshot.modelData.name; forceActiveFocus(); selectAll() }
                        // Clicking elsewhere cancels the rename, so no shortcut stays off.
                        onActiveFocusChanged: {
                            history.renameFocused = activeFocus
                            if (!activeFocus && history.renaming === snapshot.index)
                                history.renaming = -1
                        }
                        Component.onDestruction: history.renameFocused = false
                        Keys.onReturnPressed: history.rename(snapshot.index, text)
                        Keys.onEnterPressed: history.rename(snapshot.index, text)
                        Keys.onEscapePressed: history.renaming = -1
                    }
                }
                GridLayout {
                    Layout.fillWidth: true
                    columns: history.width < 260 ? 2 : 4
                    rowSpacing: 0
                    ActionButton {
                        objectName: "restoreSnapshot_" + snapshot.index
                        Layout.fillWidth: true
                        horizontalPadding: 3
                        text: qsTr("Restore")
                        highlighted: true
                        enabled: history.canEdit
                        Accessible.name: qsTr("Restore %1").arg(snapshot.modelData.name)
                        onClicked: {
                            if (backend.restoreSnapshot(snapshot.index))
                                history.status = qsTr("Restored “%1”. Undo takes it back.").arg(snapshot.modelData.name)
                        }
                    }
                    ActionButton {
                        objectName: "compareSnapshot_" + snapshot.index
                        Layout.fillWidth: true
                        horizontalPadding: 3
                        text: qsTr("Compare")
                        enabled: history.canEdit
                        Accessible.name: qsTr("Compare %1 with the edit").arg(snapshot.modelData.name)
                        onClicked: backend.setBefore(1, snapshot.index)
                    }
                    ActionButton {
                        objectName: "renameSnapshot_" + snapshot.index
                        Layout.fillWidth: true
                        horizontalPadding: 3
                        text: history.renaming === snapshot.index ? qsTr("Done") : qsTr("Rename")
                        // Done must not take focus from the field, which would cancel the rename first.
                        focusPolicy: Qt.NoFocus
                        enabled: history.canEdit
                        Accessible.name: qsTr("Rename %1").arg(snapshot.modelData.name)
                        onClicked: {
                            if (history.renaming === snapshot.index)
                                history.rename(snapshot.index, renameLoader.item.text)
                            else
                                history.renaming = snapshot.index
                        }
                    }
                    ActionButton {
                        objectName: "deleteSnapshot_" + snapshot.index
                        Layout.fillWidth: true
                        horizontalPadding: 3
                        text: history.confirmingDelete === snapshot.index ? qsTr("Delete?") : qsTr("Delete")
                        enabled: history.canEdit
                        Accessible.name: history.confirmingDelete === snapshot.index
                            ? qsTr("Confirm deleting %1").arg(snapshot.modelData.name)
                            : qsTr("Delete %1").arg(snapshot.modelData.name)
                        onClicked: history.remove(snapshot.index)
                    }
                }
            }
        }
    }
    // A virtual copy (issue #16) is its own library photo sharing the original's file.
    PanelSection {
        sectionName: "versions"
        title: qsTr("Versions")
        Label {
            objectName: "versionStatus"
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            color: theme.text.secondary
            text: backend.isVirtualCopy ? qsTr("This is the virtual copy “%1”, sharing the original's file.").arg(backend.versionName)
                                        : qsTr("This is the original.")
        }
        // One a row where both don't fit side by side.
        GridLayout {
            Layout.fillWidth: true
            columns: history.width < 260 ? 1 : 2
            ActionButton {
                objectName: "createVirtualCopy"
                Layout.fillWidth: true
                horizontalPadding: 3
                text: qsTr("Create virtual copy")
                enabled: history.canEdit && history.versionsEditable
                onClicked: {
                    if (backend.createVirtualCopy())
                        history.status = qsTr("Made the virtual copy “%1”.").arg(backend.versionName)
                }
            }
            ActionButton {
                objectName: "removeVirtualCopy"
                Layout.fillWidth: true
                horizontalPadding: 3
                visible: backend.isVirtualCopy
                text: qsTr("Remove copy…")
                Accessible.name: qsTr("Remove the virtual copy %1").arg(backend.versionName)
                enabled: history.canEdit && history.versionsEditable
                onClicked: removeDialog.open()
            }
        }
        Repeater {
            model: history.versionList.length
            delegate: ActionButton {
                required property int index
                readonly property var version: history.versionList[index] ?? ({key: "", name: ""})
                objectName: "compareVersion_" + index
                Layout.fillWidth: true
                horizontalPadding: 3
                text: version.name === "" ? qsTr("Compare with the original") : qsTr("Compare with “%1”").arg(version.name)
                enabled: history.canEdit
                onClicked: backend.setBefore(3, version.key)
            }
        }
    }
    AppDialog {
        id: removeDialog
        objectName: "removeVirtualCopyDialog"
        title: qsTr("Remove virtual copy")
        // The copy the dialog names, which Remove removes only if it's still the open photo.
        property string name: ""
        property string key: ""
        onAboutToShow: {
            name = backend.versionName
            key = backend.photoKey
        }
        standardButtons: Dialog.Cancel
        ColumnLayout {
            width: parent.width
            Label {
                Layout.fillWidth: true
                Layout.maximumWidth: 420
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
                text: qsTr("Remove the virtual copy “%1”? Its edits, history, and snapshots are removed and can't be restored. The original photo and its file aren't changed.").arg(removeDialog.name)
            }
            ActionButton {
                objectName: "confirmRemoveVirtualCopy"
                Layout.alignment: Qt.AlignRight
                text: qsTr("Remove")
                highlighted: true
                onClicked: {
                    removeDialog.close()
                    if (backend.removeVirtualCopy(removeDialog.key))
                        history.status = qsTr("Removed the virtual copy “%1”.").arg(removeDialog.name)
                    else
                        history.status = qsTr("The virtual copy can't be removed right now.")
                }
            }
        }
    }
    PanelSection {
        sectionName: "history"
        title: qsTr("History")
        Label {
            Layout.fillWidth: true
            text: qsTr("Choose a step to go back to it. A new edit after an earlier step replaces the later ones.")
            wrapMode: Text.Wrap
            color: theme.text.secondary
        }
        Repeater {
            objectName: "historySteps"
            // Newest first.
            model: history.steps.length
            delegate: RowLayout {
                id: stepRow
                required property int index
                readonly property int stepIndex: history.steps.length - 1 - index
                Layout.fillWidth: true
                spacing: 2
                AppItemDelegate {
                    id: step
                    readonly property int stepIndex: stepRow.stepIndex
                    readonly property bool current: stepIndex === backend.historyStep
                    objectName: "historyStep_" + stepIndex
                    Layout.fillWidth: true
                    enabled: history.canEdit
                    highlighted: current
                    text: history.stepText(stepIndex, history.steps[stepIndex]?.groups ?? [])
                    Accessible.name: current ? qsTr("%1, current step").arg(text) : text
                    // Undone steps.
                    muted: stepIndex > backend.historyStep
                    onClicked: backend.goToHistoryStep(stepIndex)
                }
                // Shows this step as Before beside the edit (issue #16).
                ActionButton {
                    objectName: "compareStep_" + stepRow.stepIndex
                    horizontalPadding: 3
                    text: qsTr("Compare")
                    enabled: history.canEdit
                    Accessible.name: qsTr("Compare step %1 with the edit").arg(stepRow.stepIndex + 1)
                    onClicked: backend.setBefore(2, stepRow.stepIndex)
                }
            }
        }
    }
}
