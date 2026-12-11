import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The latest import, export, or catalog result, or the work in progress.
RowLayout {
    id: messages
    property int statusCode: 0
    property int skippedDuplicates: 0
    // Import notes: the photos imported, without or with the sidecar named after them.
    property int unreadableSidecars: 0
    property int differingSidecars: 0
    property int copiedPhotos: -1
    property int failedCopies: 0
    property bool copyCancelled: false
    property bool savingBeforeQuit: false
    property string pickerError: ""

    visible: backend.copyImportActive ||
             (operationStatus.text.length > 0 && !backend.catalogTransferError &&
              (backend.catalogTransfer || (!backend.catalogLoadError && !backend.catalogSaveError)))

    Label {
        id: operationStatus
        objectName: "operationStatus"
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        textFormat: Text.PlainText
        opacity: 0.8
        visible: text.length > 0
        readonly property string status: [
            "", qsTr("No new photos to import."), qsTr("Some files could not be opened."),
            qsTr("Choose a different filename to protect the original."),
            qsTr("Photo exported."), qsTr("Export failed. Choose a writable JPEG or PNG destination."),
            qsTr("The selected photo changed. Open Export again."),
            qsTr("Catalog backup saved."),
            backend.catalogRecoveryPath
                ? qsTr("Catalog restored. The previous catalog is in the recovery folder.")
                : qsTr("Catalog restored."),
            qsTr("Choose an existing writable folder for copies."),
            qsTr("Original relinked."),
            qsTr("A filename prefix cannot contain path separators."),
            qsTr("Choose a readable source folder."),
            qsTr("Using the changed file as the original."),
            qsTr("Export failed: the metadata couldn't be added. Export again without metadata.")
        ][messages.statusCode]
        readonly property string copyStatus: messages.copiedPhotos < 0 ? ""
            : messages.copyCancelled ? qsTr("Copy import cancelled. Photos added (%1).").arg(messages.copiedPhotos)
            : qsTr("Copy import complete. Photos added (%1).").arg(messages.copiedPhotos)
        text: backend.catalogTransfer ? qsTr("Working on the catalog…")
            : messages.savingBeforeQuit && backend.catalogSaving ? qsTr("Saving the catalog…")
            : backend.copyImportActive ? (backend.copyImportCancelling
                ? qsTr("Cancelling copy import…") : qsTr("Copying photos…"))
            : backend.busy ? qsTr("Processing photos…") : messages.pickerError ||
            [status, copyStatus,
             messages.skippedDuplicates > 0 ? qsTr("Skipped exact duplicates (%1).").arg(messages.skippedDuplicates) : "",
             messages.unreadableSidecars > 0
                ? qsTr("Imported without unreadable sidecars (%1).").arg(messages.unreadableSidecars) : "",
             messages.differingSidecars > 0
                ? qsTr("Two different sidecars found; used the one without the file extension (%1).")
                    .arg(messages.differingSidecars) : "",
             messages.failedCopies > 0 ? qsTr("Could not open or copy files (%1).").arg(messages.failedCopies) : ""]
                .filter(message => message.length > 0).join(" ")
    }

    ActionButton {
        objectName: "cancelCopyImport"
        text: qsTr("Cancel copy import")
        visible: backend.copyImportActive
        enabled: !backend.copyImportCancelling
        onClicked: backend.cancelCopyImport()
    }
}
