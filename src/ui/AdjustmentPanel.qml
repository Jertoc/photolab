import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The detail view's side panel: Develop and Effects tabs, with the histogram, the
// adjustment sliders, and the crop, reset, and rotate actions, and the Info tab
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
    readonly property bool showingInfo: effectTabs.currentIndex === 2
    // Whether the Develop tab, where Pick neutral lives, is showing.
    readonly property bool showingDevelop: effectTabs.currentIndex === 0
    readonly property bool editingText: metadataPanel.editingText

    // Emitted before an adjustment changes, so the window shows the edit.
    signal adjusting()
    signal startCrop()
    signal rotate(bool clockwise)
    signal togglePickNeutral()

    // Between Develop and Effects; from Info, back to Develop.
    function switchTab() { effectTabs.currentIndex = effectTabs.currentIndex === 0 ? 1 : 0 }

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
                model: panel.showingInfo ? []
                    : effectTabs.currentIndex === 0
                    ? backend.controlLabels.slice(0, backend.firstEffectControl)
                    : backend.controlLabels.slice(backend.firstEffectControl)
                delegate: ColumnLayout {
                    id: adjustment
                    required property int index
                    required property string modelData
                    readonly property int control: index + (effectTabs.currentIndex === 0 ? 0 : backend.firstEffectControl)
                    readonly property string label: {
                        const language = translator.language
                        return qsTranslate("Adjustments", modelData)
                    }
                    Layout.fillWidth: true
                    spacing: 0
                    RowLayout {
                        Layout.fillWidth: true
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
                        Accessible.name: adjustment.label
                        onMoved: {
                            panel.adjusting()
                            backend.adjust(adjustment.control, value)
                            if (!pressed)
                                backend.finishAdjustment()
                        }
                        onPressedChanged: if (!pressed) backend.finishAdjustment()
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
