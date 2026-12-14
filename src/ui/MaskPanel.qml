import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The Masks tab (issue #22): the open photo's masks, Add linear, Add radial, and Add brush, and the
// chosen mask's name, Invert, feather, and local adjustments, with its handles on the photo
// (MaskOverlay) and its overlay (O). A brush mask (slice 2) has the brush's settings instead of a
// feather: Paint or Erase, Size, Feather, and Flow, for the next strokes painted on the photo. Range
// masks (slice 3): a luminance mask's Low, High, and each end's smoothness; a color mask's samples,
// picked by clicking the photo (MaskOverlay), and Amount.
ColumnLayout {
    id: maskPanel
    property bool canEdit: false
    property bool compact: false
    property bool showOverlay: false
    // The chosen mask, or -1; its handles show on the photo.
    property int chosen: -1
    readonly property var masks: backend.masks
    readonly property var current: chosen >= 0 && chosen < masks.length ? masks[chosen] : null
    readonly property bool editingText: nameField.activeFocus
    // The local controls in Mask::Local order.
    readonly property var localLabels: [QT_TR_NOOP("Exposure"), QT_TR_NOOP("Contrast"), QT_TR_NOOP("Highlights"),
                                        QT_TR_NOOP("Shadows"), QT_TR_NOOP("Temperature"), QT_TR_NOOP("Tint"),
                                        QT_TR_NOOP("Saturation")]
    signal adjusting()
    signal toggleOverlay()

    // The brush, for strokes still to paint: Size 1 to 100 is a radius of size / 400 half diagonals.
    readonly property bool brushChosen: current !== null && current.kind === "brush"
    readonly property bool luminanceChosen: current !== null && current.kind === "luminance"
    readonly property bool colorChosen: current !== null && current.kind === "color"
    property int brushSize: 20
    property int brushFeather: 50
    property int brushFlow: 100
    property bool brushErase: false
    readonly property real brushRadius: brushSize / 400
    // [ and ] (WindowShortcuts, only while a brush mask is chosen): a quarter smaller or larger.
    function resizeBrush(larger) {
        brushSize = Math.max(1, Math.min(100, larger ? Math.max(brushSize + 1, Math.round(brushSize * 1.25))
                                                    : Math.min(brushSize - 1, Math.round(brushSize / 1.25))))
    }

    spacing: compact ? 2 : 4
    // Another photo starts on its first mask; a deleted mask moves the choice to the one before.
    readonly property int photo: backend.selected
    onPhotoChanged: chosen = backend.masks.length > 0 ? 0 : -1
    onMasksChanged: {
        if (chosen >= masks.length)
            chosen = masks.length - 1
        else if (chosen < 0 && masks.length > 0)
            chosen = 0
    }
    // The field follows the chosen mask, and its name as undo and redo change it, except while typed in.
    function nameOf(index) { return index >= 0 && index < masks.length ? masks[index].name : "" }
    onChosenChanged: nameField.text = nameOf(chosen)
    onCurrentChanged: if (!nameField.activeFocus) nameField.text = nameOf(chosen)

    function add(kind) {
        adjusting()
        const index = backend.addMask(kind)
        if (index >= 0)
            chosen = index
    }

    Label {
        objectName: "masksUnknown"
        visible: backend.masksUnknown
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        opacity: 0.8
        text: qsTr("This photo has masks from a newer Photo Lab. This version can't show or change them, and keeps them as they are.")
    }
    RowLayout {
        Layout.fillWidth: true
        spacing: 4
        ActionButton {
            objectName: "addLinearMask"
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            horizontalPadding: 3
            text: qsTr("Add linear")
            enabled: maskPanel.canEdit && !backend.masksUnknown && maskPanel.masks.length < backend.maxMasks
            onClicked: maskPanel.add(0)
        }
        ActionButton {
            objectName: "addRadialMask"
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            horizontalPadding: 3
            text: qsTr("Add radial")
            enabled: maskPanel.canEdit && !backend.masksUnknown && maskPanel.masks.length < backend.maxMasks
            onClicked: maskPanel.add(1)
        }
    }
    ActionButton {
        objectName: "addBrushMask"
        Layout.fillWidth: true
        horizontalPadding: 3
        text: qsTr("Add brush")
        enabled: maskPanel.canEdit && !backend.masksUnknown && maskPanel.masks.length < backend.maxMasks
        onClicked: maskPanel.add(2)
    }
    RowLayout {
        Layout.fillWidth: true
        spacing: 4
        ActionButton {
            objectName: "addLuminanceMask"
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            horizontalPadding: 3
            text: qsTr("Add luminance")
            Accessible.name: qsTr("Add luminance range")
            enabled: maskPanel.canEdit && !backend.masksUnknown && maskPanel.masks.length < backend.maxMasks
            onClicked: maskPanel.add(3)
        }
        ActionButton {
            objectName: "addColorMask"
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            horizontalPadding: 3
            text: qsTr("Add color")
            Accessible.name: qsTr("Add color range")
            enabled: maskPanel.canEdit && !backend.masksUnknown && maskPanel.masks.length < backend.maxMasks
            onClicked: maskPanel.add(4)
        }
    }
    Label {
        visible: maskPanel.masks.length === 0 && !backend.masksUnknown
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        opacity: 0.8
        text: qsTr("A mask adjusts part of the photo: a linear one fades across it, a radial one inside or outside an ellipse, a brush where you paint, a luminance or color range where the photo has those tones or colors.")
    }
    Repeater {
        model: maskPanel.masks
        delegate: ActionButton {
            required property int index
            required property var modelData
            objectName: "mask" + index
            Layout.fillWidth: true
            Layout.preferredHeight: 34
            horizontalPadding: 6
            checkable: true
            checked: maskPanel.chosen === index
            highlighted: checked
            text: modelData.invert ? qsTr("%1 (inverted)").arg(modelData.name) : modelData.name
            Accessible.name: text
            onClicked: maskPanel.chosen = index
        }
    }
    ColumnLayout {
        visible: maskPanel.current !== null
        Layout.fillWidth: true
        Layout.topMargin: 6
        spacing: maskPanel.compact ? 2 : 4
        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            opacity: 0.8
            text: maskPanel.brushChosen ? qsTr("Paint on the photo to add to the mask, or erase to take it away. [ and ] change the size.")
                : maskPanel.luminanceChosen ? qsTr("The mask covers the photo's tones from Low to High, fading out over each end's smoothness.")
                : maskPanel.colorChosen ? qsTr("Click the photo to pick the color to adjust; Shift-click to add another, up to 5. Amount widens the range around them.")
                : qsTr("Drag the handles on the photo to place the mask.")
        }
        TextField {
            id: nameField
            objectName: "maskName"
            Layout.fillWidth: true
            Layout.topMargin: 8
            enabled: maskPanel.canEdit
            maximumLength: 64
            placeholderText: qsTr("Mask name")
            Accessible.name: qsTr("Mask name")
            onEditingFinished: {
                if (maskPanel.current && text.trim() !== maskPanel.current.name
                        && !backend.renameMask(maskPanel.chosen, text))
                    text = maskPanel.current.name
                else if (maskPanel.current)
                    text = maskPanel.current.name
            }
            Keys.onEscapePressed: {
                text = maskPanel.current ? maskPanel.current.name : ""
                focus = false
            }
        }
        RowLayout {
            Layout.fillWidth: true
            CheckBox {
                id: invertBox
                objectName: "maskInvert"
                text: qsTr("Invert")
                enabled: maskPanel.canEdit
                onToggled: backend.setMaskInvert(maskPanel.chosen, checked)
                Binding on checked { value: maskPanel.current ? maskPanel.current.invert : false }
            }
            CheckBox {
                objectName: "maskOverlay"
                Layout.fillWidth: true
                text: qsTr("Overlay")
                checked: maskPanel.showOverlay
                onClicked: maskPanel.toggleOverlay()
            }
        }
        // The brush's settings, for the strokes still to paint.
        ColumnLayout {
            visible: maskPanel.brushChosen
            Layout.fillWidth: true
            spacing: 0
            RowLayout {
                Layout.fillWidth: true
                spacing: 4
                ActionButton {
                    objectName: "brushPaint"
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    horizontalPadding: 3
                    text: qsTr("Paint")
                    highlighted: !maskPanel.brushErase
                    Accessible.checked: !maskPanel.brushErase
                    onClicked: maskPanel.brushErase = false
                }
                ActionButton {
                    objectName: "brushErase"
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    horizontalPadding: 3
                    text: qsTr("Erase")
                    highlighted: maskPanel.brushErase
                    Accessible.checked: maskPanel.brushErase
                    onClicked: maskPanel.brushErase = true
                }
            }
            Repeater {
                model: [{key: "brushSize", label: QT_TR_NOOP("Size"), from: 1},
                        {key: "brushFeather", label: QT_TR_NOOP("Feather"), from: 0},
                        {key: "brushFlow", label: QT_TR_NOOP("Flow"), from: 1}]
                delegate: ColumnLayout {
                    id: setting
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: 0
                    RowLayout {
                        Layout.fillWidth: true
                        Label { Layout.fillWidth: true; text: qsTranslate("MaskPanel", setting.modelData.label) }
                        Label {
                            objectName: setting.modelData.key + "Value"
                            opacity: 0.8
                            text: maskPanel[setting.modelData.key]
                        }
                    }
                    Slider {
                        objectName: setting.modelData.key
                        Layout.fillWidth: true
                        Layout.preferredHeight: maskPanel.compact ? 18 : 26
                        from: setting.modelData.from
                        to: 100
                        stepSize: 1
                        value: maskPanel[setting.modelData.key]
                        Accessible.name: qsTr("Brush %1").arg(qsTranslate("MaskPanel", setting.modelData.label))
                        onMoved: maskPanel[setting.modelData.key] = value
                    }
                }
            }
        }
        // A luminance range: L* from Low to High, each end fading over its smoothness.
        Repeater {
            model: maskPanel.luminanceChosen
                ? [{key: "low", label: QT_TR_NOOP("Low"), name: "maskLow"},
                   {key: "high", label: QT_TR_NOOP("High"), name: "maskHigh"},
                   {key: "lowSmoothness", label: QT_TR_NOOP("Low smoothness"), name: "maskLowSmoothness"},
                   {key: "highSmoothness", label: QT_TR_NOOP("High smoothness"), name: "maskHighSmoothness"}]
                : []
            delegate: ColumnLayout {
                id: range
                required property int index
                required property var modelData
                readonly property int amount: maskPanel.current ? maskPanel.current[modelData.key] : 0
                Layout.fillWidth: true
                spacing: 0
                RowLayout {
                    Layout.fillWidth: true
                    Label { Layout.fillWidth: true; text: qsTranslate("MaskPanel", range.modelData.label) }
                    Label { objectName: range.modelData.name + "Value"; opacity: 0.8; text: range.amount }
                }
                Slider {
                    objectName: range.modelData.name
                    Layout.fillWidth: true
                    Layout.preferredHeight: maskPanel.compact ? 18 : 26
                    // Low can't pass High, nor High Low.
                    from: range.index === 1 && maskPanel.current ? maskPanel.current.low : 0
                    to: range.index === 0 && maskPanel.current ? maskPanel.current.high : 100
                    stepSize: 1
                    value: range.amount
                    enabled: maskPanel.canEdit
                    Accessible.name: qsTr("Luminance %1").arg(qsTranslate("MaskPanel", range.modelData.label))
                    onMoved: {
                        maskPanel.adjusting()
                        backend.setMaskRange(maskPanel.chosen, range.index, value)
                        if (!pressed)
                            backend.finishAdjustment()
                    }
                    onPressedChanged: if (!pressed) backend.finishAdjustment()
                }
            }
        }
        // A color range: its samples, each removable, and how far around them it reaches.
        ColumnLayout {
            visible: maskPanel.colorChosen
            Layout.fillWidth: true
            spacing: 2
            Label {
                objectName: "maskSampleCount"
                Layout.fillWidth: true
                opacity: 0.8
                text: maskPanel.current && maskPanel.colorChosen
                    ? (maskPanel.current.samples.length === 0 ? qsTr("No color picked yet.")
                                                              : qsTr("%1 of 5 colors").arg(maskPanel.current.samples.length))
                    : ""
            }
            Repeater {
                model: maskPanel.colorChosen && maskPanel.current ? maskPanel.current.samples : []
                delegate: RowLayout {
                    id: sample
                    required property int index
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: 6
                    Rectangle {
                        objectName: "maskSample" + sample.index
                        width: 22
                        height: 22
                        radius: 3
                        color: sample.modelData.color
                        border.color: Qt.rgba(0.5, 0.5, 0.5, 0.8)
                        Accessible.role: Accessible.Graphic
                        Accessible.name: qsTr("Color %1").arg(sample.index + 1)
                    }
                    Label {
                        Layout.fillWidth: true
                        opacity: 0.8
                        elide: Text.ElideRight
                        text: qsTr("L %1  a %2  b %3").arg(Math.round(sample.modelData.l))
                                  .arg(Math.round(sample.modelData.a)).arg(Math.round(sample.modelData.b))
                    }
                    ActionButton {
                        objectName: "removeSample" + sample.index
                        horizontalPadding: 6
                        text: qsTr("Remove")
                        Accessible.name: qsTr("Remove color %1").arg(sample.index + 1)
                        enabled: maskPanel.canEdit
                        onClicked: {
                            maskPanel.adjusting()
                            backend.removeMaskSample(maskPanel.chosen, sample.index)
                        }
                    }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                Label { Layout.fillWidth: true; text: qsTr("Amount") }
                Label {
                    objectName: "maskAmountValue"
                    opacity: 0.8
                    text: maskPanel.current ? maskPanel.current.amount : 0
                }
            }
            Slider {
                objectName: "maskAmount"
                Layout.fillWidth: true
                Layout.preferredHeight: maskPanel.compact ? 18 : 26
                from: 0
                to: 100
                stepSize: 1
                value: maskPanel.current ? maskPanel.current.amount : 0
                enabled: maskPanel.canEdit
                Accessible.name: qsTr("Color range amount")
                onMoved: {
                    maskPanel.adjusting()
                    backend.setMaskAmount(maskPanel.chosen, value)
                    if (!pressed)
                        backend.finishAdjustment()
                }
                onPressedChanged: if (!pressed) backend.finishAdjustment()
            }
        }
        ColumnLayout {
            visible: maskPanel.current !== null && maskPanel.current.kind === "radial"
            Layout.fillWidth: true
            spacing: 0
            RowLayout {
                Layout.fillWidth: true
                Label { Layout.fillWidth: true; text: qsTr("Feather") }
                Label { opacity: 0.8; text: maskPanel.current ? maskPanel.current.feather : 0 }
            }
            Slider {
                objectName: "maskFeather"
                Layout.fillWidth: true
                Layout.preferredHeight: maskPanel.compact ? 18 : 26
                from: 0
                to: 100
                stepSize: 1
                value: maskPanel.current ? maskPanel.current.feather : 0
                enabled: maskPanel.canEdit
                Accessible.name: qsTr("Feather")
                onMoved: {
                    maskPanel.adjusting()
                    backend.setMaskFeather(maskPanel.chosen, value)
                    if (!pressed)
                        backend.finishAdjustment()
                }
                onPressedChanged: if (!pressed) backend.finishAdjustment()
            }
        }
        Repeater {
            model: maskPanel.localLabels
            delegate: ColumnLayout {
                id: local
                required property int index
                required property string modelData
                readonly property int amount: maskPanel.current ? maskPanel.current.local[index] : 0
                Layout.fillWidth: true
                spacing: 0
                RowLayout {
                    Layout.fillWidth: true
                    Label { Layout.fillWidth: true; text: qsTranslate("MaskPanel", local.modelData) }
                    Label {
                        objectName: "maskLocalValue" + local.index
                        opacity: 0.8
                        // A local Exposure of 100 adds 3 EV.
                        text: local.index === 0
                            ? qsTr("%1 EV").arg((local.amount * 3 / 100).toLocaleString(Qt.locale(), 'f', 2))
                            : local.amount.toLocaleString(Qt.locale(), 'f', 0)
                    }
                }
                Slider {
                    objectName: "maskLocal" + local.index
                    Layout.fillWidth: true
                    Layout.preferredHeight: maskPanel.compact ? 18 : 26
                    from: -100
                    to: 100
                    stepSize: 1
                    value: local.amount
                    enabled: maskPanel.canEdit
                    Accessible.name: qsTr("Mask %1").arg(qsTranslate("MaskPanel", local.modelData))
                    onMoved: {
                        maskPanel.adjusting()
                        backend.setMaskLocal(maskPanel.chosen, local.index, value)
                        if (!pressed)
                            backend.finishAdjustment()
                    }
                    onPressedChanged: if (!pressed) backend.finishAdjustment()
                }
            }
        }
        GridLayout {
            columns: 2
            Layout.fillWidth: true
            ActionButton {
                objectName: "resetMask"
                Layout.fillWidth: true
                horizontalPadding: 3
                text: qsTr("Reset mask")
                enabled: maskPanel.canEdit
                onClicked: backend.resetMask(maskPanel.chosen)
            }
            ActionButton {
                objectName: "deleteMask"
                Layout.fillWidth: true
                horizontalPadding: 3
                text: qsTr("Delete mask")
                enabled: maskPanel.canEdit
                onClicked: backend.removeMask(maskPanel.chosen)
            }
        }
    }
}
