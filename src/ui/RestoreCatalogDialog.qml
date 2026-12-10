import QtQuick
import QtQuick.Controls

// Confirms replacing the active catalog with a chosen backup.
AppDialog {
    id: restoreDialog
    property url source

    objectName: "restoreCatalogDialog"
    implicitWidth: 400
    title: qsTr("Restore this catalog backup?")
    closePolicy: Popup.CloseOnEscape
    footer: DialogButtonBox {
        alignment: Qt.AlignRight
        LayoutMirroring.enabled: restoreDialog.rightToLeft
        LayoutMirroring.childrenInherit: true
        ActionButton {
            text: qsTr("Restore")
            enabled: backend.canRestoreCatalog
            onClicked: {
                restoreDialog.close()
                backend.restoreCatalogBackup(restoreDialog.source)
            }
        }
        ActionButton { text: qsTr("Cancel"); onClicked: restoreDialog.close() }
    }
    contentItem: Label {
        wrapMode: Text.Wrap
        LayoutMirroring.enabled: restoreDialog.rightToLeft
        text: qsTr("This replaces the active library and saved edits. Photo Lab keeps a copy of the previous catalog. Original photos stay in their folders.")
    }
}
