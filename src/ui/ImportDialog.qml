import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Confirms picked files or a scanned folder, referenced in place or copied to a folder.
AppDialog {
    id: importDialog
    objectName: "importSelectionDialog"
    implicitWidth: 400
    title: qsTr("Import photos")
    closePolicy: Popup.CloseOnEscape
    property var selectedUrls: []
    property var folderFiles: []
    property var excludedRows: ({})
    property string destination: ""
    property string pickerError: ""
    readonly property bool copyMode: importMode.currentIndex === 1
    readonly property int selectionCount: folderFiles.length > 0
        ? folderFiles.length - Object.keys(excludedRows).length : selectedUrls.length

    signal chooseDestination()

    function setIncluded(row, included) {
        const exclusions = Object.assign({}, excludedRows)
        if (included)
            delete exclusions[row]
        else
            exclusions[row] = true
        excludedRows = exclusions
    }

    onClosed: {
        selectedUrls = []
        folderFiles = []
        excludedRows = ({})
        destination = ""
        importPrefix.text = ""
        importMode.currentIndex = 0
    }
    footer: DialogButtonBox {
        alignment: Qt.AlignRight
        LayoutMirroring.enabled: importDialog.rightToLeft
        LayoutMirroring.childrenInherit: true
        ActionButton { text: qsTr("Cancel"); onClicked: importDialog.reject() }
        ActionButton {
            objectName: "confirmImport"
            text: qsTr("Import")
            highlighted: true
            enabled: !backend.busy && importDialog.selectionCount > 0 &&
                     (!importDialog.copyMode || (importDialog.destination.length > 0 && importPrefix.acceptableInput))
            onClicked: importDialog.accept()
        }
    }
    onAccepted: {
        const urls = folderFiles.length > 0
            ? folderFiles.filter((file, index) => !excludedRows[index]).map(file => file.url)
            : selectedUrls
        if (copyMode)
            backend.importCopies(urls, destination, importPrefix.text)
        else
            backend.importPhotos(urls)
    }
    contentItem: ColumnLayout {
        LayoutMirroring.enabled: importDialog.rightToLeft
        LayoutMirroring.childrenInherit: true

        ComboBox {
            id: importMode
            objectName: "importMode"
            Layout.fillWidth: true
            Accessible.name: qsTr("Import mode")
            model: [qsTr("Reference in place"), qsTr("Copy to folder")]
        }

        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: importDialog.copyMode
                ? qsTr("Copy %1 selected files into the chosen folder?").arg(importDialog.selectionCount)
                : qsTr("Add %1 selected files to the catalog? The originals will stay in their current folders.")
                    .arg(importDialog.selectionCount)
        }

        ListView {
            objectName: "folderImportFiles"
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(190, contentHeight)
            visible: importDialog.folderFiles.length > 0
            clip: true
            model: importDialog.folderFiles
            ScrollBar.vertical: ScrollBar {}
            delegate: CheckBox {
                required property var modelData
                required property int index
                width: ListView.view.width
                text: modelData.name
                checked: !importDialog.excludedRows[index]
                onToggled: importDialog.setIncluded(index, checked)
            }
        }

        TextField {
            id: importPrefix
            objectName: "importPrefix"
            Layout.fillWidth: true
            visible: importDialog.copyMode
            placeholderText: qsTr("Filename prefix (optional)")
            Accessible.name: placeholderText
            validator: RegularExpressionValidator { regularExpression: /^[^/\\]*$/ }
        }

        ActionButton {
            objectName: "chooseImportDestination"
            visible: importDialog.copyMode
            text: qsTr("Choose a destination folder")
            onClicked: importDialog.chooseDestination()
        }

        Label {
            Layout.fillWidth: true
            visible: importDialog.copyMode && importDialog.destination.length > 0
            text: importDialog.destination
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
        }

        Label {
            Layout.fillWidth: true
            visible: importDialog.copyMode && importDialog.pickerError.length > 0
            text: importDialog.pickerError
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
        }
    }
}
