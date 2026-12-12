import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The History tab (issue #16): the open photo's named snapshots, which can be saved, restored as a
// new undo step, renamed, and deleted, and its undo history, newest first, where a step can be
// chosen as undo and redo would. Both are saved in the catalog and survive a restart.
ColumnLayout {
    id: history
    property bool canEdit: false
    // The snapshot whose name is being edited, or -1.
    property int renaming: -1
    // The snapshot waiting for a second Delete press, or -1.
    property int confirmingDelete: -1
    property string status: ""
    // Read once for all the rows.
    readonly property var steps: backend.historySteps
    readonly property bool editingText: snapshotName.activeFocus || renaming >= 0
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
        const language = translator.language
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

    Label {
        text: qsTr("Snapshots")
        font.weight: Font.DemiBold
    }
    RowLayout {
        Layout.fillWidth: true
        TextField {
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
        objectName: "snapshotStatus"
        Layout.fillWidth: true
        visible: history.status !== ""
        text: history.status
        wrapMode: Text.Wrap
        textFormat: Text.PlainText
        opacity: 0.8
    }
    Label {
        visible: backend.snapshots.length === 0
        text: qsTr("No snapshots yet.")
        opacity: 0.7
    }
    Repeater {
        model: backend.snapshots
        delegate: ColumnLayout {
            id: snapshot
            required property var modelData
            required property int index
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
                TextField {
                    objectName: "renameSnapshotField_" + snapshot.index
                    text: snapshot.modelData.name
                    maximumLength: 64
                    Accessible.name: qsTr("New name for %1").arg(snapshot.modelData.name)
                    Component.onCompleted: { forceActiveFocus(); selectAll() }
                    Keys.onReturnPressed: history.rename(snapshot.index, text)
                    Keys.onEnterPressed: history.rename(snapshot.index, text)
                    Keys.onEscapePressed: history.renaming = -1
                }
            }
            RowLayout {
                Layout.fillWidth: true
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
                    objectName: "renameSnapshot_" + snapshot.index
                    Layout.fillWidth: true
                    horizontalPadding: 3
                    text: history.renaming === snapshot.index ? qsTr("Done") : qsTr("Rename")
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

    Label {
        Layout.topMargin: 8
        text: qsTr("History")
        font.weight: Font.DemiBold
    }
    Label {
        Layout.fillWidth: true
        text: qsTr("Choose a step to go back to it. A new edit after an earlier step replaces the later ones.")
        wrapMode: Text.Wrap
        opacity: 0.7
    }
    Repeater {
        objectName: "historySteps"
        // Newest first.
        model: history.steps.length
        delegate: ItemDelegate {
            id: step
            required property int index
            readonly property int stepIndex: history.steps.length - 1 - index
            readonly property bool current: stepIndex === backend.historyStep
            objectName: "historyStep_" + stepIndex
            Layout.fillWidth: true
            enabled: history.canEdit
            highlighted: current
            text: history.stepText(stepIndex, history.steps[stepIndex]?.groups ?? [])
            Accessible.name: current ? qsTr("%1, current step").arg(text) : text
            opacity: stepIndex > backend.historyStep ? 0.6 : 1
            onClicked: backend.goToHistoryStep(stepIndex)
        }
    }
}
