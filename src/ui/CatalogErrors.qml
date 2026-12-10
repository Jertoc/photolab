import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Catalog load, save, and backup or restore failures.
ColumnLayout {
    visible: !!backend.catalogLoadError || !!backend.catalogSaveError || !!backend.catalogTransferError

    RowLayout {
        Layout.fillWidth: true
        visible: !!backend.catalogLoadError || !!backend.catalogSaveError
        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            text: backend.catalogLoadError
                ? qsTr("Could not open the photo catalog. %1").arg(backend.catalogLoadError)
                : qsTr("Could not save to the photo catalog. %1").arg(backend.catalogSaveError)
        }
        ActionButton {
            visible: !!backend.catalogSaveError
            text: qsTr("Retry save")
            onClicked: backend.retryCatalogSave()
        }
    }

    Label {
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        textFormat: Text.PlainText
        visible: !!backend.catalogTransferError
        text: qsTr("Catalog operation failed. %1").arg(backend.catalogTransferError)
    }
}
