import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Scheduled catalog backups (issue #243): how often the open catalog is backed up when Photo Lab quits
// or switches catalogs, into which folder, and how many backups of each catalog to keep. Kept per user,
// so every catalog follows the same schedule; old backups are never removed unless a number is chosen.
AppDialog {
    id: scheduleDialog
    objectName: "backupScheduleDialog"
    implicitWidth: 460
    title: qsTr("Scheduled backups")
    closePolicy: Popup.CloseOnEscape
    property string folder: ""
    property string message: ""
    readonly property var intervals: ["off", "exit", "daily", "weekly"]

    function save() {
        const result = backend.setBackupSchedule(intervals[scheduleInterval.currentIndex], folder,
                                                 scheduleLimit.checked ? scheduleKeep.value : 0)
        message = {
            saved: qsTr("Schedule saved."),
            invalid: qsTr("Choose a folder for the backups."),
            unreadable: qsTr("The catalog settings file can't be read, so the schedule wasn't saved."),
            failed: qsTr("The schedule couldn't be saved.")
        }[result] || ""
        if (result === "saved")
            close()
    }

    onAboutToShow: {
        const schedule = backend.backupSchedule
        scheduleInterval.currentIndex = Math.max(0, intervals.indexOf(schedule.interval))
        folder = schedule.folder
        scheduleLimit.checked = schedule.keep > 0
        scheduleKeep.value = schedule.keep > 0 ? schedule.keep : 10
        message = schedule.readable ? "" : qsTr("The catalog settings file can't be read, so the schedule can't be changed.")
    }
    footer: DialogButtons {
        ActionButton { text: qsTr("Cancel"); onClicked: scheduleDialog.close() }
        ActionButton {
            objectName: "saveBackupSchedule"
            text: qsTr("Save")
            enabled: backend.backupSchedule.readable
            onClicked: scheduleDialog.save()
        }
    }

    contentItem: ColumnLayout {
        spacing: 10
        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            color: theme.text.secondary
            text: qsTr("When a backup is due, Photo Lab backs up the open catalog without asking as it quits or opens another catalog. Each backup is checked as a restore would check it.")
        }
        RowLayout {
            Label { text: qsTr("Back up") }
            AppComboBox {
                id: scheduleInterval
                objectName: "backupInterval"
                Layout.fillWidth: true
                model: [qsTr("Never"), qsTr("Every time Photo Lab quits"), qsTr("Once a day"), qsTr("Once a week")]
            }
        }
        RowLayout {
            enabled: scheduleInterval.currentIndex > 0
            Label {
                Layout.fillWidth: true
                elide: Text.ElideMiddle
                textFormat: Text.PlainText
                text: scheduleDialog.folder || qsTr("No backup folder chosen")
            }
            ActionButton {
                objectName: "chooseBackupFolder"
                text: qsTr("Choose folder…")
                onClicked: backend.chooseBackupFolder()
            }
        }
        RowLayout {
            enabled: scheduleInterval.currentIndex > 0
            AppCheckBox {
                id: scheduleLimit
                objectName: "backupLimit"
                text: qsTr("Keep only the newest")
            }
            AppSpinBox {
                id: scheduleKeep
                objectName: "backupKeep"
                enabled: scheduleLimit.checked
                from: 1
                to: 999
                editable: true
            }
            Label { text: qsTr("backups of each catalog") }
        }
        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            color: theme.text.secondary
            text: scheduleLimit.checked
                ? qsTr("After a new backup is written and checked, older scheduled backups of the same catalog beyond this number are deleted. Other files in the folder are never touched.")
                : qsTr("Older backups are never deleted.")
        }
        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            visible: text.length > 0
            text: scheduleDialog.message
        }
    }
}
