import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The jobs of the last export of several photos (issue #11): each photo with its state and, when it
// wasn't written, why. Retry exports again only the photos that weren't written. The jobs last for
// the session, until the next export or Clear.
AppDialog {
    id: queue
    objectName: "exportQueue"
    title: qsTr("Export queue")
    implicitWidth: 520

    // Matches BatchExport::JobState and JobReason.
    function stateText(state) {
        return [qsTr("Waiting"), qsTr("Exporting…"), qsTr("Exported"), qsTr("Skipped"), qsTr("Failed"),
                qsTr("Not started")][state] || ""
    }
    function reasonText(reason) {
        return ["", qsTr("The original is offline."), qsTr("The original changed or isn't the cataloged file."),
                qsTr("The original can't be read."), qsTr("No free file name for the template."),
                qsTr("The folder couldn't be written."), qsTr("The metadata couldn't be added."),
                qsTr("Too large for AVIF."), qsTr("Its camera profile is missing. Add the profile again."),
                qsTr("It couldn't be developed through its camera profile."),
                qsTr("Its look is missing. Add the look again."),
                qsTr("It has masks from a newer Photo Lab, which this version can't apply. Open it in that version to export it."),
                qsTr("It has heal or clone spots from a newer Photo Lab, which this version can't apply. Open it in that version to export it.")][reason] || ""
    }

    footer: DialogButtons {
        ActionButton {
            objectName: "exportQueueCancel"
            text: qsTr("Cancel export")
            visible: backend.batchExportActive
            enabled: !backend.batchExportCancelling
            onClicked: backend.cancelBatchExport()
        }
        ActionButton {
            objectName: "exportQueueRetry"
            text: qsTr("Retry unfinished")
            visible: !backend.batchExportActive
            enabled: backend.batchExportCanRetry && !backend.busy
            onClicked: backend.retryBatchExport()
        }
        ActionButton {
            objectName: "exportQueueClear"
            text: qsTr("Clear")
            visible: !backend.batchExportActive
            enabled: jobs.count > 0
            onClicked: {
                backend.clearBatchQueue()
                queue.close()
            }
        }
        ActionButton { text: qsTr("Close"); onClicked: queue.close() }
    }
    contentItem: ListView {
        id: jobs
        objectName: "exportQueueJobs"
        implicitWidth: 480
        implicitHeight: Math.min(contentHeight, 360)
        clip: true
        model: backend.batchQueue
        ScrollBar.vertical: AppScrollBar {}
        delegate: ColumnLayout {
            id: row
            required property string name
            required property int jobState
            required property int reason
            required property string output
            readonly property string stateLabel: queue.stateText(jobState)
            // The written file's name, else why it wasn't written.
            readonly property string detail: jobState === 2 ? output : queue.reasonText(reason)
            width: ListView.view.width
            spacing: 0
            Accessible.role: Accessible.ListItem
            Accessible.name: [row.name, row.stateLabel, row.detail].filter(part => part.length > 0).join(", ")
            RowLayout {
                Layout.fillWidth: true
                Label {
                    Layout.fillWidth: true
                    text: row.name
                    elide: Text.ElideMiddle
                }
                Label {
                    objectName: "exportQueueState"
                    text: row.stateLabel
                    font.weight: row.jobState === 4 ? theme.fontWeight.strong : theme.fontWeight.regular
                }
            }
            Label {
                objectName: "exportQueueDetail"
                Layout.fillWidth: true
                visible: text.length > 0
                color: theme.text.secondary
                wrapMode: Text.Wrap
                text: row.detail
            }
        }
    }
}
