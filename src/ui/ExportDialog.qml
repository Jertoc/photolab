import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// What the export embeds and how it is encoded, asked before the native file chooser opens. Each
// export starts from the defaults: the metadata included, the location left out, JPEG quality 95,
// and the rendered size.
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

    // A spin box's typed text, which Return reaches before the box commits it, within its range.
    // Text the locale can't parse (fromLocaleString throws) leaves the box's own value.
    function typedValue(box) {
        try {
            const typed = box.valueFromText(box.contentItem.text, box.locale)
            return isNaN(typed) ? box.value : Math.max(box.from, Math.min(box.to, typed))
        } catch (error) {
            return box.value
        }
    }

    function start() {
        includeMetadata.checked = true
        includeLocation.checked = false
        quality.value = 95
        limitSize.checked = false
        longEdge.value = 2048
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
    onAccepted: backend.exportCurrent(includeMetadata.checked, includeMetadata.checked && includeLocation.checked,
                                      typedValue(quality), limitSize.checked ? typedValue(longEdge) : 0)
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
            KeyNavigation.down: quality
            Keys.onReturnPressed: exportDialog.confirm()
            Keys.onEnterPressed: exportDialog.confirm()
        }

        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            opacity: 0.8
            text: qsTr("The GPS position where the photo was taken")
        }

        RowLayout {
            Layout.fillWidth: true
            Label {
                Layout.fillWidth: true
                text: qsTr("JPEG quality")
            }
            // Up and Down change the value; Tab and Shift+Tab move on.
            SpinBox {
                id: quality
                objectName: "exportQuality"
                from: 1
                to: 100
                value: 95
                editable: true
                Accessible.name: qsTr("JPEG quality")
                Accessible.description: qsTr("Higher is sharper and larger. PNG is lossless and ignores it.")
                Keys.onReturnPressed: exportDialog.confirm()
                Keys.onEnterPressed: exportDialog.confirm()
            }
        }

        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            opacity: 0.8
            text: qsTr("Higher is sharper and larger. PNG is lossless and ignores it.")
        }

        RowLayout {
            Layout.fillWidth: true
            CheckBox {
                id: limitSize
                objectName: "exportLimitSize"
                Layout.fillWidth: true
                text: qsTr("Limit the longest side")
                Accessible.name: text
                Accessible.description: qsTr("Scaled down to fit, never enlarged")
                Keys.onReturnPressed: exportDialog.confirm()
                Keys.onEnterPressed: exportDialog.confirm()
            }
            SpinBox {
                id: longEdge
                objectName: "exportLongEdge"
                from: 1
                to: 65535
                value: 2048
                stepSize: 100
                editable: true
                enabled: limitSize.checked
                Accessible.name: qsTr("Longest side in pixels")
                Accessible.description: qsTr("Scaled down to fit, never enlarged")
                Keys.onReturnPressed: exportDialog.confirm()
                Keys.onEnterPressed: exportDialog.confirm()
            }
        }

        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            opacity: 0.8
            text: qsTr("Scaled down to fit, never enlarged")
        }
    }
}
