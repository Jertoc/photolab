import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The detail view's side panel: Develop, Color, and Effects tabs, with the histogram,
// the adjustment sliders, and the crop, reset, and rotate actions, and the Info tab
// with the photo's metadata.
Rectangle {
    id: panel
    property color panelColor
    property color lineColor
    property bool canEdit: false
    property bool cropping: false
    property bool compact: false
    property bool pickingNeutral: false
    property bool neutralTooDark: false
    readonly property bool showingInfo: effectTabs.currentIndex === 3
    // The color mixer's tab (issue #14).
    readonly property bool showingColor: effectTabs.currentIndex === 1
    // Whether the Develop tab, where Pick neutral lives, is showing.
    readonly property bool showingDevelop: effectTabs.currentIndex === 0
    readonly property bool editingText: metadataPanel.editingText

    // Emitted before an adjustment changes, so the window shows the edit.
    signal adjusting()
    signal startCrop()
    signal rotate(bool clockwise)
    signal togglePickNeutral()

    // Develop, Color, Effects, and around again; from Info, back to Develop.
    function switchTab() { effectTabs.currentIndex = effectTabs.currentIndex >= 2 ? 0 : effectTabs.currentIndex + 1 }

    // One control's label, value, and slider; the label shown may be shorter than the accessible name.
    component AdjustmentSlider: ColumnLayout {
        id: adjustment
        property int control
        property string label
        property string accessibleName: label
        property color swatch: "transparent"
        Layout.fillWidth: true
        spacing: 0
        RowLayout {
            Layout.fillWidth: true
            Rectangle {
                visible: adjustment.swatch.a > 0
                Layout.preferredWidth: 10
                Layout.preferredHeight: 10
                radius: 5
                color: adjustment.swatch
            }
            Label { Layout.fillWidth: true; text: adjustment.label }
            Label {
                opacity: 0.8
                text: {
                    const language = translator.language
                    const value = backend.values[adjustment.control]
                    const locale = Qt.locale()
                    return adjustment.control === 0
                        ? qsTr("%1 EV").arg((value / 100).toLocaleString(locale, 'f', 2))
                        : value.toLocaleString(locale, 'f', 0)
                }
            }
        }
        Slider {
            Layout.fillWidth: true
            Layout.preferredHeight: panel.compact ? 18 : 26
            objectName: "adjustmentSlider" + adjustment.control
            from: backend.controlMinimum(adjustment.control)
            to: backend.controlMaximum(adjustment.control)
            stepSize: adjustment.control === 0 ? 5 : 1
            value: backend.values[adjustment.control]
            enabled: panel.canEdit && !panel.cropping
            Accessible.name: adjustment.accessibleName
            onMoved: {
                panel.adjusting()
                backend.adjust(adjustment.control, value)
                if (!pressed)
                    backend.finishAdjustment()
            }
            onPressedChanged: if (!pressed) backend.finishAdjustment()
        }
    }

    component AdjustmentTab: TabButton {
        id: tab
        height: effectTabs.height
        padding: 0
        Material.roundedScale: theme.radius
        contentItem: Label {
            text: tab.text
            color: tab.checked ? theme.accent : theme.foreground
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }
        background: Rectangle {
            color: tab.activeFocus || tab.hovered ? panel.lineColor : "transparent"
            radius: theme.radius
        }
    }

    radius: theme.radius
    border.color: panel.lineColor
    color: panel.panelColor

    ScrollView {
        anchors.fill: parent
        anchors.margins: panel.compact ? 10 : 14
        contentWidth: availableWidth
        clip: true

        ColumnLayout {
            width: parent.width
            spacing: panel.compact ? 2 : 4
            TabBar {
                id: effectTabs
                objectName: "adjustmentTabs"
                Layout.fillWidth: true
                Layout.preferredHeight: panel.compact ? 30 : 36
                background: Rectangle { color: panel.panelColor; radius: theme.radius }

                AdjustmentTab { text: qsTr("Develop") }
                AdjustmentTab { objectName: "colorTab"; text: qsTr("Color") }
                AdjustmentTab { text: qsTr("Effects") }
                AdjustmentTab { objectName: "infoTab"; text: qsTr("Info") }
            }
            MetadataPanel {
                id: metadataPanel
                objectName: "metadataPanel"
                Layout.fillWidth: true
                visible: panel.showingInfo
                compact: panel.compact
            }
            Label { text: qsTr("Histogram"); opacity: 0.8; visible: !panel.showingInfo }
            Rectangle {
                visible: !panel.showingInfo
                Layout.fillWidth: true
                Layout.preferredHeight: panel.compact ? 40 : 58
                color: theme.background
                radius: theme.radius
                Canvas {
                    id: graph
                    anchors.fill: parent
                    anchors.margins: 5
                    property var bins: backend.histogram
                    property color ink: theme.accent
                    onBinsChanged: requestPaint()
                    onInkChanged: requestPaint()
                    onWidthChanged: requestPaint()
                    onHeightChanged: requestPaint()
                    onPaint: {
                        const ctx = getContext("2d")
                        ctx.clearRect(0, 0, width, height)
                        ctx.fillStyle = ink
                        const barWidth = width / bins.length
                        for (let i = 0; i < bins.length; ++i) {
                            const barHeight = Math.sqrt(bins[i]) * height
                            ctx.fillRect(i * barWidth, height - barHeight, Math.max(1, barWidth - 1), barHeight)
                        }
                    }
                }
            }

            Repeater {
                // English labels from the adjustment table, in control order.
                model: effectTabs.currentIndex === 0
                    ? backend.controlLabels.slice(0, backend.firstColorControl)
                    : effectTabs.currentIndex === 2
                    ? backend.controlLabels.slice(backend.firstEffectControl)
                    : []
                delegate: AdjustmentSlider {
                    required property int index
                    required property string modelData
                    control: index + (effectTabs.currentIndex === 0 ? 0 : backend.firstEffectControl)
                    label: {
                        const language = translator.language
                        return qsTranslate("Adjustments", modelData)
                    }
                }
            }
            // The color mixer (issue #14): one property, Hue, Saturation, or Luminance, for the eight
            // color ranges, in the table's order.
            RowLayout {
                id: mixer
                // The property the range sliders edit: 0 Hue, 1 Saturation, 2 Luminance.
                property int property: 0
                visible: panel.showingColor
                Layout.fillWidth: true
                spacing: 4
                Repeater {
                    model: [QT_TR_NOOP("Hue"), QT_TR_NOOP("Saturation"), QT_TR_NOOP("Luminance")]
                    delegate: ActionButton {
                        required property int index
                        required property string modelData
                        objectName: "mixerProperty" + index
                        Layout.fillWidth: true
                        Layout.preferredWidth: 1
                        Layout.preferredHeight: 34
                        horizontalPadding: 3
                        text: {
                            const language = translator.language
                            return qsTranslate("AdjustmentPanel", modelData)
                        }
                        checkable: true
                        checked: mixer.property === index
                        onClicked: mixer.property = index
                    }
                }
            }
            Repeater {
                model: panel.showingColor ? [
                    {name: QT_TR_NOOP("Red"), swatch: "#e0403a"},
                    {name: QT_TR_NOOP("Orange"), swatch: "#ec8a2e"},
                    {name: QT_TR_NOOP("Yellow"), swatch: "#e6cf3a"},
                    {name: QT_TR_NOOP("Green"), swatch: "#52b649"},
                    {name: QT_TR_NOOP("Aqua"), swatch: "#3ac3c0"},
                    {name: QT_TR_NOOP("Blue"), swatch: "#3f6fe0"},
                    {name: QT_TR_NOOP("Purple"), swatch: "#8a4fd8"},
                    {name: QT_TR_NOOP("Magenta"), swatch: "#d548b8"}
                ] : []
                delegate: AdjustmentSlider {
                    required property int index
                    required property var modelData
                    control: backend.firstColorControl + mixer.property * 8 + index
                    swatch: modelData.swatch
                    label: {
                        const language = translator.language
                        return qsTranslate("AdjustmentPanel", modelData.name)
                    }
                    // The full name from the table, such as "Red saturation".
                    accessibleName: {
                        const language = translator.language
                        return qsTranslate("Adjustments", backend.controlLabels[control])
                    }
                }
            }
            // Auto tone, and white balance from a point that should be neutral (issue #13), on the
            // Develop tab.
            RowLayout {
                visible: effectTabs.currentIndex === 0
                Layout.fillWidth: true
                spacing: 4
                ActionButton {
                    objectName: "autoTone"
                    Layout.fillWidth: true
                    // Equal halves, whatever the labels' lengths.
                    Layout.preferredWidth: 1
                    Layout.preferredHeight: 38
                    horizontalPadding: 3
                    text: qsTr("Auto tone")
                    enabled: panel.canEdit && !panel.cropping
                    Accessible.description: qsTr("Sets exposure, highlights, shadows, whites, and blacks for a balanced range.")
                    onClicked: {
                        panel.adjusting()
                        backend.autoTone()
                    }
                }
                ActionButton {
                    objectName: "pickNeutral"
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    Layout.preferredHeight: 38
                    horizontalPadding: 3
                    text: qsTr("Pick neutral")
                    checkable: true
                    checked: panel.pickingNeutral
                    enabled: panel.canEdit && !panel.cropping
                    Accessible.description: neutralHint.text
                    onClicked: panel.togglePickNeutral()
                }
            }
            Label {
                id: neutralHint
                objectName: "neutralHint"
                visible: effectTabs.currentIndex === 0 && (panel.pickingNeutral || panel.neutralTooDark)
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                opacity: 0.8
                text: panel.neutralTooDark
                    ? qsTr("That point is too dark to set the white balance. Pick a lighter neutral area.")
                    : qsTr("Click a point in the photo that should be neutral gray or white.")
            }
            CurveEditor {
                id: curveEditor
                objectName: "curveEditor"
                visible: effectTabs.currentIndex === 0
                Layout.fillWidth: true
                Layout.topMargin: 6
                canEdit: panel.canEdit && !panel.cropping
                lineColor: panel.lineColor
                onAdjusting: panel.adjusting()
            }
            GridLayout {
                visible: !panel.showingInfo
                columns: 2
                rowSpacing: 2
                Layout.fillWidth: true
                ActionButton {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 38
                    horizontalPadding: 3
                    text: qsTr("Crop")
                    enabled: panel.canEdit && !backend.busy && !panel.cropping
                    onClicked: panel.startCrop()
                }
                ActionButton {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 38
                    horizontalPadding: 3
                    text: qsTr("Reset")
                    enabled: panel.canEdit && !panel.cropping
                    onClicked: backend.reset()
                }
                ActionButton {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 38
                    horizontalPadding: 3
                    text: qsTr("Rotate left")
                    enabled: panel.canEdit && !panel.cropping
                    onClicked: panel.rotate(false)
                }
                ActionButton {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 38
                    horizontalPadding: 3
                    text: qsTr("Rotate right")
                    enabled: panel.canEdit && !panel.cropping
                    onClicked: panel.rotate(true)
                }
            }
        }
    }
}
