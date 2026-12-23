import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Catalog load, save, and backup or restore failures, and which catalog opened when it wasn't the one
// expected (issue #243).
ColumnLayout {
    visible: !!backend.catalogLoadError || !!backend.catalogSaveError || !!backend.catalogTransferError
             || !!backend.catalogNotice

    RowLayout {
        Layout.fillWidth: true
        visible: !!backend.catalogNotice
        Label {
            objectName: "catalogNotice"
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            text: backend.catalogNotice
        }
        ActionButton {
            text: qsTr("Dismiss")
            onClicked: backend.dismissCatalogNotice()
        }
    }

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

    // A long one scrolls, so it never pushes the window's controls, such as Undo, out of view (issue #298).
    PanelScroll {
        id: transferError
        objectName: "catalogTransferError"
        Layout.fillWidth: true
        Layout.preferredHeight: Math.min(transferErrorText.implicitHeight, Math.round((Window.height || 540) / 4))
        visible: !!backend.catalogTransferError
        Label {
            id: transferErrorText
            objectName: "catalogTransferErrorText"
            width: transferError.innerWidth
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            text: qsTr("Catalog operation failed. %1").arg(backend.catalogTransferError)
        }
    }
}
