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
    property var batchResult: ({ written: -1, skipped: 0, failed: 0, cancelled: false })
    property bool savingBeforeQuit: false
    property string pickerError: ""
    // The last copy, paste, or undo of a paste of settings (issue #15).
    property string pasteMessage: ""
    // Asks for the export queue (ExportQueueDialog).
    signal showQueue()

    // A queue keeps the row for Show queue, but not over a catalog error, which has its own place.
    visible: backend.copyImportActive || backend.batchExportActive ||
             (!backend.catalogTransferError && !backend.catalogLoadError && !backend.catalogSaveError &&
              backend.batchQueueCount > 0) ||
             (operationStatus.text.length > 0 && !backend.catalogTransferError &&
              (backend.catalogTransfer || (!backend.catalogLoadError && !backend.catalogSaveError)))

    Label {
        id: operationStatus
        objectName: "operationStatus"
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        textFormat: Text.PlainText
        color: theme.text.secondary
        visible: text.length > 0
        readonly property string status: [
            "", qsTr("No new photos to import."), qsTr("Some files could not be opened."),
            qsTr("Choose a different filename to protect the original."),
            qsTr("Photo exported."), qsTr("Export failed. Choose a writable JPEG, PNG, TIFF, AVIF, or JPEG XL destination."),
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
            qsTr("Export failed: the metadata couldn't be added. Export again without metadata."),
            qsTr("Choose an existing writable folder for the export."),
            qsTr("Photo Lab was busy or the library changed. Export the photos again."),
            qsTr("Export failed: AVIF holds at most 32768 pixels a side and 268 megapixels. Limit the longest side or choose another format."),
            qsTr("A DNG keeps the camera RAW data, so it can't limit the longest side, sharpen, add a watermark, or convert the color profile. Turn those off to export a DNG."),
            qsTr("Only a camera RAW photo from a supported Bayer sensor can be exported as DNG. Choose JPEG, PNG, TIFF, AVIF, or JPEG XL."),
            qsTr("Export failed. Choose a writable DNG destination, or export as JPEG, PNG, TIFF, AVIF, or JPEG XL."),
            qsTr("The export folder is gone or can't be written. Export the photos again."),
            qsTr("A DNG can't keep straighten, perspective, distortion or fringe corrections, or a lens profile. Set them to 0 and remove the profile, or choose JPEG, PNG, TIFF, AVIF, or JPEG XL."),
            qsTr("A DNG keeps the camera RAW data, so it can't use a camera profile. Choose the built-in camera color, or JPEG, PNG, TIFF, AVIF, or JPEG XL."),
            qsTr("Export failed: this photo's camera profile is missing. Add the profile again, or choose another."),
            qsTr("Export failed: Photo Lab couldn't develop this photo through its camera profile. Choose the built-in camera color or another profile."),
            qsTr("Export failed: this photo's look is missing. Add the look again, or choose another."),
            qsTr("A DNG can't keep masks. Delete the masks, or choose JPEG, PNG, TIFF, AVIF, or JPEG XL."),
            qsTr("Export failed: this photo has masks from a newer Photo Lab, which this version can't apply. Open it in that version to export it."),
            qsTr("The stroke stopped: this photo's brush strokes are at the most a photo keeps (20,000 points, or less painted with a large brush). Undo strokes or delete a brush mask to paint more."),
            qsTr("A DNG can't keep heal or clone spots. Delete the spots, or choose JPEG, PNG, TIFF, AVIF, or JPEG XL."),
            qsTr("Export failed: this photo has heal or clone spots from a newer Photo Lab, which this version can't apply. Open it in that version to export it."),
            qsTr("This photo has 500 spots, the most a photo keeps. Delete spots to add more."),
            qsTr("A DNG can't keep lens blur. Set its Amount to 0, or choose JPEG, PNG, TIFF, AVIF, or JPEG XL."),
            qsTr("The stroke stopped: lens blur's brushes are at the most a photo keeps (20,000 points, or less painted with a large brush). Undo strokes to paint more."),
            qsTr("Removed from the catalog. Their files weren't changed."),
            qsTr("Moved to the trash."),
            qsTr("Photo renamed."),
            qsTr("Folder created."),
            qsTr("Folder renamed."),
            qsTr("Folder moved."),
            qsTr("Put back in the catalog."),
            qsTr("Put back from the trash."),
            // 43 is unused; 44 is the import's invalid file name template (issue #240).
            "",
            qsTr("A file name template uses only {name}, {date}, {time}, {title}, and {counter}, without /."),
            qsTr("Upright found no usable lines in this photo, so nothing changed."),
            // Multiple catalogs and scheduled backups (issue #243).
            qsTr("Catalog opened: %1.").arg(backend.catalogPath),
            qsTr("Scheduled catalog backup saved.")
        ][messages.statusCode]
        readonly property string batchStatus: messages.batchResult.written < 0 ? ""
            : [messages.batchResult.cancelled ? qsTr("Export cancelled. Photos exported (%1).").arg(messages.batchResult.written)
                                              : qsTr("Photos exported (%1).").arg(messages.batchResult.written),
               messages.batchResult.skipped > 0
                ? qsTr("Skipped photos whose original is offline, changed, or unreadable (%1).").arg(messages.batchResult.skipped) : "",
               messages.batchResult.failed > 0
                ? qsTr("Photos that couldn't be exported (%1).").arg(messages.batchResult.failed) : ""]
                .filter(message => message.length > 0).join(" ")
        readonly property string copyStatus: messages.copiedPhotos < 0 ? ""
            : messages.copyCancelled ? qsTr("Copy import cancelled. Photos added (%1).").arg(messages.copiedPhotos)
            : qsTr("Copy import complete. Photos added (%1).").arg(messages.copiedPhotos)
        text: backend.catalogTransfer ? qsTr("Working on the catalog…")
            : messages.savingBeforeQuit && backend.catalogSaving ? qsTr("Saving the catalog…")
            : backend.copyImportActive ? (backend.copyImportCancelling
                ? qsTr("Cancelling copy import…") : qsTr("Copying photos…"))
            : backend.batchExportActive ? (backend.batchExportCancelling
                ? qsTr("Cancelling the export…")
                : qsTr("Exporting photos (%1 of %2)…").arg(backend.batchExportDone + 1).arg(backend.batchExportTotal))
            : backend.busy ? qsTr("Processing photos…") : messages.pickerError || messages.pasteMessage ||
            [status, copyStatus, batchStatus,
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

    ActionButton {
        objectName: "showExportQueue"
        text: qsTr("Show queue")
        visible: backend.batchQueueCount > 0
        onClicked: messages.showQueue()
    }

    ActionButton {
        objectName: "cancelBatchExport"
        text: qsTr("Cancel export")
        visible: backend.batchExportActive
        enabled: !backend.batchExportCancelling
        onClicked: backend.cancelBatchExport()
    }
}
