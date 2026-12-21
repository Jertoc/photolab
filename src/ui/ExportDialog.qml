import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// What the export embeds and how it is encoded, asked before the native file chooser opens. Each
// export starts from the defaults: the metadata included, the location left out, quality 95,
// the rendered size, no sharpening, no watermark, and sRGB. A saved preset fills in the choices when
// chosen; presets are per user and shared with `photolab export --preset`. With batch, the same
// choices export every photo the library shows into a folder chosen next, as JPEG.
AppDialog {
    id: exportDialog
    objectName: "exportOptionsDialog"
    implicitWidth: 460
    title: batch ? qsTr("Export photos (%1)").arg(batchCount) : qsTr("Export photo")
    closePolicy: Popup.CloseOnEscape

    property bool batch: false
    // The photos shown when the dialog opened; the export takes those shown when a folder is asked for.
    property int batchCount: 0
    // The suffixes of the batch's formats, in the order of its menu.
    readonly property var batchFormats: ["jpg", "png", "tif", "avif", "jxl"]

    // The chooser's suggested file name for the template, or for a batch the first photo's name in an
    // empty folder; empty while the template is invalid. Checked only while open: the suggestion looks
    // for files with that name.
    readonly property string nameExample: !opened ? ""
        : batch ? (batchCount > 0 ? backend.batchExportNameExample(nameTemplate.text, batchFormats[batchFormat.currentIndex]) : "")
        : backend.selected >= 0 ? backend.exportNameExample(nameTemplate.text) : ""

    // Return continues only when the button would: never while the editor is busy or the file name
    // template is invalid.
    function confirm() {
        if (!backend.busy && nameExample.length > 0)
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

    // Sets the choices from the preset at index in backend.exportPresets.
    function applyPreset(index) {
        const preset = backend.exportPresets[index]
        if (!preset)
            return
        includeMetadata.checked = preset.includeMetadata
        includeLocation.checked = preset.includeLocation
        quality.value = preset.quality
        limitSize.checked = preset.longEdge > 0
        longEdge.value = preset.longEdge > 0 ? preset.longEdge : 2048
        nameTemplate.text = preset.nameTemplate
        sharpening.currentIndex = preset.sharpening
        watermarkText.text = preset.watermark.text
        watermarkPosition.currentIndex = preset.watermark.position
        watermarkSize.value = preset.watermark.size
        watermarkOpacity.value = preset.watermark.opacity
        colorProfile.currentIndex = preset.colorProfile
    }

    // The watermark as Backend takes it; none without text.
    function watermark() {
        return {text: watermarkText.text, position: watermarkPosition.currentIndex,
                size: typedValue(watermarkSize), opacity: typedValue(watermarkOpacity)}
    }

    function presetMessage(result) {
        switch (result) {
        case "saved": return qsTr("Preset saved.")
        case "deleted": return qsTr("Preset deleted.")
        case "invalidName": return qsTr("Name the preset with 1 to 64 characters.")
        case "invalid": return qsTr("Choose a quality from 1 to 100, a longest side up to 65535 pixels, and a watermark on one line.")
        case "unreadable": return qsTr("The presets file can't be read, so it was left unchanged.")
        case "missing": return qsTr("That preset no longer exists.")
        case "deleteFailed": return qsTr("The preset couldn't be deleted.")
        default: return qsTr("The preset couldn't be saved.")
        }
    }

    function savePreset() {
        const name = presetName.text
        const result = backend.saveExportPreset(name, includeMetadata.checked,
                                                includeMetadata.checked && includeLocation.checked,
                                                typedValue(quality), limitSize.checked ? typedValue(longEdge) : 0,
                                                nameTemplate.text, sharpening.currentIndex, watermark(),
                                                colorProfile.currentIndex)
        presetStatus.text = presetMessage(result)
        if (result === "saved") {
            presetBox.currentIndex = backend.exportPresetIndex(name) + 1
            presetName.text = ""
        }
    }

    function deletePreset() {
        const result = backend.deleteExportPreset(presetBox.currentText)
        presetStatus.text = presetMessage(result === "failed" ? "deleteFailed" : result)
        presetBox.currentIndex = 0
    }

    function start(batchMode) {
        batch = batchMode === true
        batchCount = batch ? backend.shownPhotoCount() : 0
        backend.reloadExportPresets()
        presetBox.currentIndex = 0
        presetName.text = ""
        // A file Photo Lab can't read shows no presets; say why rather than show an empty menu.
        presetStatus.text = backend.exportPresetsReadable ? "" : qsTr("The presets file can't be read. Fix or remove it to save presets.")
        includeMetadata.checked = true
        includeLocation.checked = false
        quality.value = 95
        limitSize.checked = false
        longEdge.value = 2048
        sharpening.currentIndex = 0
        watermarkText.text = ""
        watermarkPosition.currentIndex = 0
        watermarkSize.value = 4
        watermarkOpacity.value = 60
        colorProfile.currentIndex = 0
        highBitDepth.checked = false
        batchFormat.currentIndex = 0
        nameTemplate.text = backend.defaultExportNameTemplate
        open()
        includeMetadata.forceActiveFocus()
    }

    footer: DialogButtons {
        ActionButton { text: qsTr("Cancel"); onClicked: exportDialog.reject() }
        ActionButton {
            objectName: "chooseExportDestination"
            text: exportDialog.batch ? qsTr("Choose folder") : qsTr("Choose destination")
            highlighted: true
            enabled: !backend.busy && exportDialog.nameExample.length > 0
            onClicked: exportDialog.accept()
        }
    }
    onAccepted: {
        const location = includeMetadata.checked && includeLocation.checked
        const size = limitSize.checked ? typedValue(longEdge) : 0
        if (batch)
            backend.chooseBatchExportFolder(includeMetadata.checked, location, typedValue(quality), size, nameTemplate.text,
                                            sharpening.currentIndex, watermark(), colorProfile.currentIndex,
                                            batchFormats[batchFormat.currentIndex], highBitDepth.checked && highBitDepth.enabled)
        else
            backend.exportCurrent(includeMetadata.checked, location, typedValue(quality), size, nameTemplate.text,
                                  sharpening.currentIndex, watermark(), colorProfile.currentIndex, highBitDepth.checked)
    }
    height: fittedHeight
    contentItem: DialogBody {

        AppCheckBox {
            id: includeMetadata
            objectName: "exportIncludeMetadata"
            Layout.fillWidth: true
            text: qsTr("Include metadata")
            Accessible.name: text
            Accessible.description: qsTr("Title, caption, creator, copyright, IPTC fields, keywords, and capture time")
            checked: true
            KeyNavigation.down: includeLocation
            Keys.onReturnPressed: exportDialog.confirm()
            Keys.onEnterPressed: exportDialog.confirm()
        }

        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: theme.text.secondary
            text: qsTr("Title, caption, creator, copyright, IPTC fields, keywords, and capture time")
        }

        AppCheckBox {
            id: includeLocation
            objectName: "exportIncludeLocation"
            Layout.fillWidth: true
            text: qsTr("Include location")
            Accessible.name: text
            Accessible.description: qsTr("The GPS position where the photo was taken, and its place names")
            enabled: includeMetadata.checked
            KeyNavigation.up: includeMetadata
            KeyNavigation.down: quality
            Keys.onReturnPressed: exportDialog.confirm()
            Keys.onEnterPressed: exportDialog.confirm()
        }

        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: theme.text.secondary
            text: qsTr("The GPS position where the photo was taken, and its place names")
        }

        RowLayout {
            Layout.fillWidth: true
            Label {
                Layout.fillWidth: true
                text: qsTr("Quality")
            }
            // Up and Down change the value; Tab and Shift+Tab move on.
            AppSpinBox {
                id: quality
                objectName: "exportQuality"
                from: 1
                to: 100
                value: 95
                editable: true
                Accessible.name: qsTr("Quality")
                Accessible.description: qsTr("For JPEG, AVIF, and JPEG XL: higher is sharper and larger, and 100 is lossless in JPEG XL. PNG and TIFF are lossless and ignore it.")
                Keys.onReturnPressed: exportDialog.confirm()
                Keys.onEnterPressed: exportDialog.confirm()
            }
        }

        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: theme.text.secondary
            text: qsTr("For JPEG, AVIF, and JPEG XL: higher is sharper and larger, and 100 is lossless in JPEG XL. PNG and TIFF are lossless and ignore it.")
        }

        RowLayout {
            Layout.fillWidth: true
            AppCheckBox {
                id: limitSize
                objectName: "exportLimitSize"
                Layout.fillWidth: true
                text: qsTr("Limit the longest side")
                Accessible.name: text
                Accessible.description: qsTr("Scaled down to fit, never enlarged")
                Keys.onReturnPressed: exportDialog.confirm()
                Keys.onEnterPressed: exportDialog.confirm()
            }
            AppSpinBox {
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
            color: theme.text.secondary
            text: qsTr("Scaled down to fit, never enlarged")
        }

        RowLayout {
            Layout.fillWidth: true
            Label {
                Layout.fillWidth: true
                text: qsTr("Output sharpening")
            }
            AppComboBox {
                id: sharpening
                objectName: "exportSharpening"
                model: [qsTr("Off"), qsTr("Low"), qsTr("Standard"), qsTr("High")]
                Accessible.name: qsTr("Output sharpening")
                Accessible.description: qsTr("Crisps detail at the size written, after any resizing")
                // With the menu closed, Return continues as in every other field; with it open, Return
                // is the menu's, choosing the highlighted level.
                function returnPressed(event) {
                    if (popup.visible) {
                        event.accepted = false
                        return
                    }
                    exportDialog.confirm()
                }
                Keys.onReturnPressed: (event) => returnPressed(event)
                Keys.onEnterPressed: (event) => returnPressed(event)
            }
        }

        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: theme.text.secondary
            text: qsTr("Crisps detail at the size written, after any resizing")
        }

        RowLayout {
            Layout.fillWidth: true
            Label {
                text: qsTr("Watermark")
            }
            AppTextField {
                id: watermarkText
                objectName: "exportWatermarkText"
                Layout.fillWidth: true
                maximumLength: 100
                placeholderText: qsTr("No watermark")
                Accessible.name: qsTr("Watermark")
                Accessible.description: qsTr("Text drawn on the export in white with a soft shadow")
                Keys.onReturnPressed: exportDialog.confirm()
                Keys.onEnterPressed: exportDialog.confirm()
            }
        }

        // Where, how large, and how strong; only with text.
        RowLayout {
            Layout.fillWidth: true
            enabled: watermarkText.text.trim().length > 0
            Label {
                Layout.fillWidth: true
                text: qsTr("Watermark position")
            }
            AppComboBox {
                id: watermarkPosition
                objectName: "exportWatermarkPosition"
                model: [qsTr("Bottom right"), qsTr("Bottom left"), qsTr("Top right"), qsTr("Top left"),
                        qsTr("Center")]
                Accessible.name: qsTr("Watermark position")
                function returnPressed(event) {
                    if (popup.visible) {
                        event.accepted = false
                        return
                    }
                    exportDialog.confirm()
                }
                Keys.onReturnPressed: (event) => returnPressed(event)
                Keys.onEnterPressed: (event) => returnPressed(event)
            }
        }

        RowLayout {
            Layout.fillWidth: true
            enabled: watermarkText.text.trim().length > 0
            Label {
                Layout.fillWidth: true
                text: qsTr("Size %")
            }
            AppSpinBox {
                id: watermarkSize
                objectName: "exportWatermarkSize"
                from: 1
                to: 20
                value: 4
                editable: true
                Accessible.name: qsTr("Watermark size, percent of the shorter side")
                Keys.onReturnPressed: exportDialog.confirm()
                Keys.onEnterPressed: exportDialog.confirm()
            }
            Label {
                text: qsTr("Opacity %")
            }
            AppSpinBox {
                id: watermarkOpacity
                objectName: "exportWatermarkOpacity"
                from: 10
                to: 100
                value: 60
                stepSize: 10
                editable: true
                Accessible.name: qsTr("Watermark opacity, percent")
                Keys.onReturnPressed: exportDialog.confirm()
                Keys.onEnterPressed: exportDialog.confirm()
            }
        }

        // A single export takes its format from the file name; a batch chooses it here.
        RowLayout {
            Layout.fillWidth: true
            visible: exportDialog.batch
            Label {
                Layout.fillWidth: true
                text: qsTr("Format")
            }
            AppComboBox {
                id: batchFormat
                objectName: "exportBatchFormat"
                model: ["JPEG", "PNG", "TIFF", "AVIF", "JPEG XL"]
                Accessible.name: qsTr("Format")
                function returnPressed(event) {
                    if (popup.visible) {
                        event.accepted = false
                        return
                    }
                    exportDialog.confirm()
                }
                Keys.onReturnPressed: (event) => returnPressed(event)
                Keys.onEnterPressed: (event) => returnPressed(event)
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Label {
                Layout.fillWidth: true
                text: qsTr("Color profile")
            }
            AppComboBox {
                id: colorProfile
                objectName: "exportColorProfile"
                model: ["sRGB", "Display P3", "Adobe RGB"]
                Accessible.name: qsTr("Color profile")
                Accessible.description: colorProfileHint.text
                // As on the sharpening menu: Return chooses while the menu is open, else continues.
                function returnPressed(event) {
                    if (popup.visible) {
                        event.accepted = false
                        return
                    }
                    exportDialog.confirm()
                }
                Keys.onReturnPressed: (event) => returnPressed(event)
                Keys.onEnterPressed: (event) => returnPressed(event)
            }
        }

        Label {
            id: colorProfileHint
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: theme.text.secondary
            text: qsTr("sRGB suits screens and the web. Display P3 and Adobe RGB keep colors outside sRGB from the original or a camera RAW, which the preview can't show; choose one when a printer or client asks for it.")
        }

        AppCheckBox {
            id: highBitDepth
            objectName: "exportHighBitDepth"
            Layout.fillWidth: true
            text: qsTr("16 bits per channel")
            Accessible.name: text
            Accessible.description: highBitDepthHint.text
            // A JPEG batch can't hold it; a single export drops it for a .jpg or .dng name.
            enabled: !exportDialog.batch || exportDialog.batchFormats[batchFormat.currentIndex] !== "jpg"
            Keys.onReturnPressed: exportDialog.confirm()
            Keys.onEnterPressed: exportDialog.confirm()
        }

        Label {
            id: highBitDepthHint
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: theme.text.secondary
            text: qsTr("Keeps smooth gradients through strong edits, for printing or further editing. PNG, TIFF, and JPEG XL hold 16 bits and AVIF 10; JPEG stays 8-bit. Files are larger.")
        }

        Label {
            objectName: "exportDngHint"
            visible: !exportDialog.batch
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: theme.text.secondary
            text: qsTr("To keep a camera RAW photo's RAW data, end the file name in .dng. Only the crop and rotation carry over, with the metadata; the longest side, sharpening, watermark, and color profile must stay off.")
        }

        RowLayout {
            Layout.fillWidth: true
            Label {
                text: qsTr("File name")
            }
            AppTextField {
                id: nameTemplate
                objectName: "exportNameTemplate"
                Layout.fillWidth: true
                text: backend.defaultExportNameTemplate
                maximumLength: 200
                Accessible.name: qsTr("File name")
                Accessible.description: exportNameHint.text
                Keys.onReturnPressed: exportDialog.confirm()
                Keys.onEnterPressed: exportDialog.confirm()
            }
        }

        Label {
            id: exportNameHint
            objectName: "exportNameExample"
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: theme.text.secondary
            text: exportDialog.nameExample.length > 0
                  ? (exportDialog.batch ? qsTr("First file: %1. Taken names are numbered.")
                                        : qsTr("Suggested: %1")).arg(exportDialog.nameExample)
                  : !backend.isValidExportNameTemplate(nameTemplate.text)
                    ? qsTr("Use text and {name}, {date}, {time}, {title}, or {counter}.")
                    : !exportDialog.opened ? ""
                    : exportDialog.batch ? qsTr("The library shows no photos to export.")
                    : qsTr("No free file name was found. Add {counter} or change the name.")
        }

        AppSeparator { Layout.fillWidth: true }

        RowLayout {
            Layout.fillWidth: true
            Label {
                Layout.fillWidth: true
                text: qsTr("Preset")
            }
            // "Custom" first; choosing a preset fills in the choices above, which can still change.
            AppComboBox {
                id: presetBox
                objectName: "exportPreset"
                Layout.preferredWidth: 200
                model: [qsTr("Custom")].concat(backend.exportPresets.map(preset => preset.name))
                Accessible.name: qsTr("Preset")
                onActivated: index => {
                    presetStatus.text = ""
                    if (index > 0)
                        exportDialog.applyPreset(index - 1)
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            AppTextField {
                id: presetName
                objectName: "exportPresetName"
                Layout.fillWidth: true
                maximumLength: 64
                placeholderText: qsTr("Preset name")
                Accessible.name: qsTr("Preset name")
                // Return saves here; it doesn't export.
                Keys.onReturnPressed: exportDialog.savePreset()
                Keys.onEnterPressed: exportDialog.savePreset()
            }
            ActionButton {
                objectName: "saveExportPreset"
                text: qsTr("Save preset")
                enabled: presetName.text.trim().length > 0
                onClicked: exportDialog.savePreset()
            }
            ActionButton {
                objectName: "deleteExportPreset"
                text: qsTr("Delete preset")
                enabled: presetBox.currentIndex > 0
                onClicked: exportDialog.deletePreset()
            }
        }

        Label {
            id: presetStatus
            objectName: "exportPresetStatus"
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            Accessible.role: Accessible.StaticText
            Accessible.name: text
        }
    }
}
