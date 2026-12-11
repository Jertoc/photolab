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
                qsTr("Too large for AVIF.")][reason] || ""
    }

    footer: DialogButtonBox {
        alignment: Qt.AlignRight
        LayoutMirroring.enabled: queue.rightToLeft
        LayoutMirroring.childrenInherit: true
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
        LayoutMirroring.enabled: queue.rightToLeft
        LayoutMirroring.childrenInherit: true
        ScrollBar.vertical: ScrollBar {}
        delegate: ColumnLayout {
            required property string name
            required property int state
            required property int reason
            required property string output
            width: ListView.view.width
            spacing: 0
            RowLayout {
                Layout.fillWidth: true
                Label {
                    Layout.fillWidth: true
                    text: name
                    elide: Text.ElideMiddle
                }
                Label {
                    text: queue.stateText(state)
                    font.bold: state === 4
                }
            }
            Label {
                Layout.fillWidth: true
                visible: text.length > 0
                opacity: 0.8
                wrapMode: Text.Wrap
                text: state === 2 ? output : queue.reasonText(reason)
            }
            Accessible.name: [name, queue.stateText(state), state === 2 ? output : queue.reasonText(reason)]
                .filter(part => part.length > 0).join(", ")
        }
    }
}
