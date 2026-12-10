import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Shown while the selected original is offline or changed since import.
ColumnLayout {
    visible: backend.sourceMissing
    spacing: 12

    Label {
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        text: backend.sourceChanged
            ? qsTr("This file changed since import, for example in another app. Use the changed file to keep editing it.")
            : backend.offlinePreviewReady
            ? qsTr("Showing a cached preview. Locate the original to edit or export at full resolution.")
            : qsTr("The original is unavailable. Restore it to its saved location to edit or export.")
    }

    RowLayout {
        ActionButton {
            objectName: "acceptChangedOriginal"
            visible: backend.sourceChanged
            enabled: backend.canBackupCatalog
            text: qsTr("Use the changed file")
            onClicked: backend.acceptChangedSource()
        }
        ActionButton {
            objectName: "locateOriginal"
            visible: backend.offlinePreviewReady
            enabled: backend.canBackupCatalog
            text: qsTr("Locate original")
            onClicked: backend.chooseReplacement()
        }
        ActionButton {
            enabled: !backend.catalogTransfer
            text: qsTr("Reload original")
            onClicked: backend.retrySource()
        }
    }
}
