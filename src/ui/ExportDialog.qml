import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// What the export embeds, asked before the native file chooser opens. Each export starts from the
// defaults: the metadata included, the location left out.
AppDialog {
    id: exportDialog
    objectName: "exportOptionsDialog"
    implicitWidth: 400
    title: qsTr("Export photo")
    closePolicy: Popup.CloseOnEscape

    // Return continues only when the button would, never while the editor is busy.
    function confirm() {
        if (!backend.busy)
            accept()
    }

    function start() {
        includeMetadata.checked = true
        includeLocation.checked = false
        open()
        includeMetadata.forceActiveFocus()
    }

    footer: DialogButtonBox {
        alignment: Qt.AlignRight
        LayoutMirroring.enabled: exportDialog.rightToLeft
        LayoutMirroring.childrenInherit: true
        ActionButton { text: qsTr("Cancel"); onClicked: exportDialog.reject() }
        ActionButton {
            objectName: "chooseExportDestination"
            text: qsTr("Choose destination")
            highlighted: true
            enabled: !backend.busy
            onClicked: exportDialog.accept()
        }
    }
    onAccepted: backend.exportCurrent(includeMetadata.checked, includeMetadata.checked && includeLocation.checked)
    contentItem: ColumnLayout {
        LayoutMirroring.enabled: exportDialog.rightToLeft
        LayoutMirroring.childrenInherit: true

        CheckBox {
            id: includeMetadata
            objectName: "exportIncludeMetadata"
            Layout.fillWidth: true
            text: qsTr("Include metadata")
            Accessible.name: text
            Accessible.description: qsTr("Title, caption, creator, copyright, keywords, and capture time")
            checked: true
            KeyNavigation.down: includeLocation
            Keys.onReturnPressed: exportDialog.confirm()
            Keys.onEnterPressed: exportDialog.confirm()
        }

        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            opacity: 0.8
            text: qsTr("Title, caption, creator, copyright, keywords, and capture time")
        }

        CheckBox {
            id: includeLocation
            objectName: "exportIncludeLocation"
            Layout.fillWidth: true
            text: qsTr("Include location")
            Accessible.name: text
            Accessible.description: qsTr("The GPS position where the photo was taken")
            enabled: includeMetadata.checked
            KeyNavigation.up: includeMetadata
            Keys.onReturnPressed: exportDialog.confirm()
            Keys.onEnterPressed: exportDialog.confirm()
        }

        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            opacity: 0.8
            text: qsTr("The GPS position where the photo was taken")
        }
    }
}
