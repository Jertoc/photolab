import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Lens blur (issue #25), on the Effects tab: a depth model makes the photo's depth map (Make depth
// map, on this computer, cancelable), then Amount sets how strong the blur is, Focus which depth stays
// sharp (100 nearest, or picked on the photo), Range how deep the sharp band is, and Transition how
// gradually the blur grows beyond it. Visualize depth shows the map over the photo, the sharp depths
// green; it is display only. Making the map again keeps the settings; Remove takes the blur away.
ColumnLayout {
    id: lensBlurPanel
    property bool canEdit: false
    property bool compact: false
    property bool pickingFocus: false
    property bool visualize: false
    signal adjusting()
    signal togglePickFocus()
    signal toggleVisualize()
    readonly property var blur: backend.lensBlur
    readonly property bool present: !!blur.present
    // In Adjustments::LensBlur's order, as setLensBlur counts them.
    readonly property var fields: ["amount", "focus", "range", "transition"]
    readonly property var labels: [QT_TR_NOOP("Amount"), QT_TR_NOOP("Focus"), QT_TR_NOOP("Range"), QT_TR_NOOP("Transition")]
    readonly property var descriptions: [
        QT_TR_NOOP("How strongly what is out of focus is blurred."),
        QT_TR_NOOP("Which depth stays sharp: 0 is the farthest, 100 the nearest."),
        QT_TR_NOOP("How deep the sharp band around the focus is."),
        QT_TR_NOOP("How gradually the blur grows beyond the sharp band.")
    ]
    Layout.fillWidth: true
    spacing: compact ? 2 : 4

    Label {
        objectName: "lensBlurHeading"
        Layout.topMargin: lensBlurPanel.compact ? 4 : 8
        text: qsTr("Lens blur")
        opacity: 0.8
        Accessible.role: Accessible.Heading
    }
    Label {
        visible: !lensBlurPanel.present && !backend.depthRunning
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        opacity: 0.8
        text: qsTr("Blurs the photo by distance, keeping one depth sharp. It starts from a depth map a model makes of the photo.")
    }
    // Remove needs no model (review of #228): a photo blurred on another computer, or before the
    // model file moved, can still have its blur taken away.
    RowLayout {
        Layout.fillWidth: true
        visible: !backend.depthRunning && (backend.depthModelReady || lensBlurPanel.present)
        spacing: 4
        ActionButton {
            objectName: "makeDepthMap"
            visible: backend.depthModelReady
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            horizontalPadding: 3
            // The same name once there is a map: a longer one doesn't fit beside Remove.
            text: qsTr("Make depth map")
            enabled: lensBlurPanel.canEdit && !backend.autoMaskRunning && !backend.autoModelChecking
            Accessible.description: lensBlurPanel.present
                ? qsTr("Runs the depth model again, keeping the lens blur settings.")
                : qsTr("Runs the depth model on this computer to find how far each part of the photo is.")
            onClicked: {
                lensBlurPanel.adjusting()
                backend.makeDepthMap()
            }
        }
        ActionButton {
            objectName: "removeLensBlur"
            visible: lensBlurPanel.present
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            horizontalPadding: 3
            text: qsTr("Remove")
            enabled: lensBlurPanel.canEdit
            Accessible.name: qsTr("Remove lens blur")
            Accessible.description: qsTr("Takes the depth map and the blur away from the photo.")
            onClicked: {
                lensBlurPanel.adjusting()
                backend.removeLensBlur()
            }
        }
    }
    RowLayout {
        visible: backend.depthRunning
        Layout.fillWidth: true
        spacing: 6
        BusyIndicator {
            running: backend.depthRunning
            Layout.preferredWidth: 24
            Layout.preferredHeight: 24
        }
        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: backend.depthMessage
        }
        ActionButton {
            objectName: "cancelDepthMap"
            text: qsTr("Cancel")
            Accessible.name: qsTr("Cancel the depth map")
            onClicked: backend.cancelAutoMask()
        }
    }
    Label {
        objectName: "depthMessage"
        visible: !backend.depthRunning && text !== ""
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        opacity: 0.8
        text: backend.depthMessage
    }
    ColumnLayout {
        visible: !backend.depthModelReady
        Layout.fillWidth: true
        spacing: 4
        Label {
            objectName: "depthModelNeeded"
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            opacity: 0.8
            text: {
                const training = backend.autoModelTraining("depth")
                const terms = training ? qsTr("%1 license; %2").arg(backend.depthModelLicense).arg(training)
                                       : qsTr("%1 license").arg(backend.depthModelLicense)
                return (lensBlurPanel.present
                        ? qsTr("Making the depth map again needs the %1 model file (%2). Photo Lab doesn't include or download models. They run on this computer only. Check the training data's terms before commercial use.")
                        : qsTr("Lens blur needs the %1 model file (%2). Photo Lab doesn't include or download models. They run on this computer only. Check the training data's terms before commercial use."))
                       .arg(backend.depthModelName).arg(terms)
            }
        }
        ActionButton {
            objectName: "chooseDepthModel"
            Layout.fillWidth: true
            horizontalPadding: 3
            text: qsTr("Choose model file…")
            enabled: !backend.autoModelChecking && !backend.depthRunning && !backend.autoMaskRunning
            onClicked: backend.chooseAutoModel("depth")
        }
    }
    Repeater {
        model: lensBlurPanel.present ? lensBlurPanel.fields : []
        delegate: ColumnLayout {
            id: setting
            required property int index
            required property string modelData
            Layout.fillWidth: true
            spacing: 0
            RowLayout {
                Layout.fillWidth: true
                Label { Layout.fillWidth: true; text: qsTr(lensBlurPanel.labels[setting.index]) }
                Label {
                    objectName: "lensBlurValue" + setting.index
                    opacity: 0.8
                    text: (lensBlurPanel.blur[setting.modelData] ?? 0).toLocaleString(Qt.locale(), 'f', 0)
                }
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 4
                Slider {
                    objectName: "lensBlurSlider" + setting.index
                    Layout.fillWidth: true
                    Layout.preferredHeight: lensBlurPanel.compact ? 18 : 26
                    from: 0
                    to: 100
                    stepSize: 1
                    value: lensBlurPanel.blur[setting.modelData] ?? 0
                    enabled: lensBlurPanel.canEdit
                    Accessible.name: qsTr("Lens blur %1").arg(qsTr(lensBlurPanel.labels[setting.index]).toLowerCase())
                    Accessible.description: qsTr(lensBlurPanel.descriptions[setting.index])
                    onMoved: {
                        lensBlurPanel.adjusting()
                        backend.setLensBlur(setting.index, Math.round(value))
                        if (!pressed)
                            backend.finishAdjustment()
                    }
                    onPressedChanged: if (!pressed) backend.finishAdjustment()
                }
                // Focus can be picked on the photo: a click there keeps that depth sharp.
                ActionButton {
                    objectName: setting.modelData === "focus" ? "pickFocus" : ""
                    visible: setting.modelData === "focus"
                    Layout.preferredHeight: lensBlurPanel.compact ? 30 : 34
                    horizontalPadding: 6
                    text: qsTr("Pick")
                    checkable: true
                    checked: lensBlurPanel.pickingFocus
                    enabled: lensBlurPanel.canEdit
                    Accessible.name: qsTr("Pick the focus")
                    Accessible.description: qsTr("Click a point in the photo to keep its depth sharp.")
                    onClicked: lensBlurPanel.togglePickFocus()
                }
            }
        }
    }
    Label {
        objectName: "focusHint"
        visible: lensBlurPanel.pickingFocus
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        opacity: 0.8
        text: qsTr("Click the point in the photo that should stay sharp.")
    }
    CheckBox {
        objectName: "visualizeDepth"
        visible: lensBlurPanel.present
        Layout.fillWidth: true
        text: qsTr("Visualize depth")
        checked: lensBlurPanel.visualize
        Accessible.description: qsTr("Shows the depth map over the photo: near is light, far is dark, and the depths kept sharp are green.")
        onClicked: lensBlurPanel.toggleVisualize()
    }
}
