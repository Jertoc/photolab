import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The Masks tab (issue #22): the open photo's masks, Add linear and Add radial, and the chosen mask's
// name, Invert, feather, and local adjustments, with its handles on the photo (MaskOverlay) and its
// overlay (O).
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
    Label {
        visible: maskPanel.masks.length === 0 && !backend.masksUnknown
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        opacity: 0.8
        text: qsTr("A mask adjusts part of the photo: a linear one fades across it, a radial one inside or outside an ellipse.")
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
            text: qsTr("Drag the handles on the photo to place the mask.")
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
