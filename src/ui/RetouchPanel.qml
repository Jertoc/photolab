import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The Retouch tab (issue #24): heal and clone spots. A click on the photo places a spot of the
// chosen type and size, its source found nearby (RetouchOverlay); the chosen spot's circle, its
// source, and the line between them show there, and either circle can be dragged. Heal or Clone,
// Size, Feather, and Opacity show the chosen spot's and change it, and are what the next spot is
// placed with; [ and ] change the size, and Delete, or the button, deletes the chosen spot.
// Visualize spots (slice 2; A) shows the photo through the spot view, its Threshold how strong an
// edge must be to show; both are display only, never in the edit.
ColumnLayout {
    id: retouchPanel
    property bool canEdit: false
    property bool compact: false
    // The chosen spot, or -1.
    property int chosen: -1
    readonly property var spots: backend.spots
    readonly property var current: chosen >= 0 && chosen < spots.length ? spots[chosen] : null
    // What the next spot is placed with: heal (0) or clone (1), and Size 1 to 100, a radius of
    // size / 1000 half diagonals; the chosen spot's when one is chosen.
    property int spotType: 0
    property int spotSize: 20
    property int spotFeather: 50
    property int spotOpacity: 100
    readonly property real spotRadius: spotSize / 1000
    readonly property bool editable: canEdit && !backend.retouchUnknown
    signal adjusting()
    property bool visualize: false
    signal toggleVisualize()
    // 0 to 100: higher shows only stronger edges.
    property int spotThreshold: 50

    spacing: compact ? 2 : 4
    readonly property int photo: backend.selected
    onPhotoChanged: chosen = -1
    // A spot taken away (by Delete, undo, or reset) moves the choice to the last one left.
    onSpotsChanged: {
        if (chosen >= spots.length)
            chosen = spots.length - 1
        follow()
    }
    onChosenChanged: follow()
    function follow() {
        const spot = chosen >= 0 && chosen < spots.length ? spots[chosen] : null
        if (!spot)
            return
        spotType = spot.type === "clone" ? 1 : 0
        spotSize = Math.max(1, Math.min(100, Math.round(spot.size * 1000)))
        spotFeather = spot.feather
        spotOpacity = spot.opacity
    }
    // A click on the photo, as fractions of it as shown.
    function place(x, y) {
        adjusting()
        const index = backend.addSpot(x, y, spotRadius, spotType, spotFeather, spotOpacity)
        if (index >= 0)
            chosen = index
    }
    function setType(type) {
        spotType = type
        if (current !== null) {
            adjusting()
            backend.setSpotType(chosen, type)
        }
    }
    // [ and ] (WindowShortcuts, while the tab shows): a quarter smaller or larger, one undo step.
    function resize(larger) {
        spotSize = Math.max(1, Math.min(100, larger ? Math.max(spotSize + 1, Math.round(spotSize * 1.25))
                                                    : Math.min(spotSize - 1, Math.round(spotSize / 1.25))))
        if (current !== null) {
            adjusting()
            backend.setSpotSize(chosen, spotRadius)
            backend.finishAdjustment()
        }
    }
    function deleteChosen() {
        if (current === null || !editable)
            return
        adjusting()
        const index = chosen
        if (backend.removeSpot(index))
            chosen = spots.length > 0 ? Math.max(0, index - 1) : -1
    }

    Label {
        objectName: "retouchUnknown"
        visible: backend.retouchUnknown
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        opacity: 0.8
        text: qsTr("This photo has heal or clone spots from a newer Photo Lab. This version can't show or change them, and keeps them as they are.")
    }
    Label {
        visible: !backend.retouchUnknown
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        opacity: 0.8
        text: qsTr("Click the photo to heal or clone a spot; its source is chosen nearby. Drag a spot's circle or its source to move it. [ and ] change the size.")
    }
    RowLayout {
        Layout.fillWidth: true
        Layout.topMargin: 6
        spacing: 4
        Repeater {
            model: [{name: "spotHeal", label: QT_TR_NOOP("Heal"), help: QT_TR_NOOP("Heal: match the surroundings")},
                    {name: "spotClone", label: QT_TR_NOOP("Clone"), help: QT_TR_NOOP("Clone: copy the source")}]
            delegate: ActionButton {
                required property int index
                required property var modelData
                objectName: modelData.name
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                horizontalPadding: 3
                checkable: true
                checked: retouchPanel.spotType === index
                highlighted: checked
                enabled: retouchPanel.editable
                text: qsTranslate("RetouchPanel", modelData.label)
                Accessible.name: qsTranslate("RetouchPanel", modelData.help)
                onClicked: retouchPanel.setType(index)
            }
        }
    }
    // Size, Feather, and Opacity: the chosen spot's, a drag one undo step; the next spot's too.
    Repeater {
        model: [{key: "spotSize", label: QT_TR_NOOP("Size"), from: 1, set: "setSpotSize"},
                {key: "spotFeather", label: QT_TR_NOOP("Feather"), from: 0, set: "setSpotFeather"},
                {key: "spotOpacity", label: QT_TR_NOOP("Opacity"), from: 0, set: "setSpotOpacity"}]
        delegate: ColumnLayout {
            id: setting
            required property var modelData
            Layout.fillWidth: true
            spacing: 0
            RowLayout {
                Layout.fillWidth: true
                Label { Layout.fillWidth: true; text: qsTranslate("RetouchPanel", setting.modelData.label) }
                Label {
                    objectName: setting.modelData.key + "Value"
                    opacity: 0.8
                    text: retouchPanel[setting.modelData.key]
                }
            }
            Slider {
                objectName: setting.modelData.key
                Layout.fillWidth: true
                Layout.preferredHeight: retouchPanel.compact ? 18 : 26
                from: setting.modelData.from
                to: 100
                stepSize: 1
                value: retouchPanel[setting.modelData.key]
                enabled: retouchPanel.editable
                Accessible.name: qsTr("Spot %1").arg(qsTranslate("RetouchPanel", setting.modelData.label).toLowerCase())
                onMoved: {
                    retouchPanel[setting.modelData.key] = value
                    if (retouchPanel.current === null)
                        return
                    retouchPanel.adjusting()
                    backend[setting.modelData.set](retouchPanel.chosen,
                                                   setting.modelData.key === "spotSize" ? value / 1000 : value)
                    if (!pressed)
                        backend.finishAdjustment()
                }
                onPressedChanged: if (!pressed) backend.finishAdjustment()
            }
        }
    }
    CheckBox {
        objectName: "visualizeSpots"
        Layout.fillWidth: true
        Layout.topMargin: 6
        text: qsTr("Visualize spots")
        checked: retouchPanel.visualize
        enabled: retouchPanel.canEdit
        Accessible.description: qsTr("Shows edges and specks in white on gray, so dust stands out")
        onClicked: retouchPanel.toggleVisualize()
    }
    ColumnLayout {
        Layout.fillWidth: true
        visible: retouchPanel.visualize
        spacing: 0
        RowLayout {
            Layout.fillWidth: true
            Label { Layout.fillWidth: true; text: qsTr("Threshold") }
            Label { objectName: "spotThresholdValue"; opacity: 0.8; text: retouchPanel.spotThreshold }
        }
        Slider {
            objectName: "spotThreshold"
            Layout.fillWidth: true
            Layout.preferredHeight: retouchPanel.compact ? 18 : 26
            from: 0
            to: 100
            stepSize: 1
            value: retouchPanel.spotThreshold
            Accessible.name: qsTr("Visualize spots threshold")
            onMoved: retouchPanel.spotThreshold = value
        }
    }
    RowLayout {
        Layout.fillWidth: true
        Layout.topMargin: 6
        Label {
            objectName: "spotCount"
            Layout.fillWidth: true
            opacity: 0.8
            text: retouchPanel.spots.length === 0 ? qsTr("No spots yet.")
                : retouchPanel.current !== null ? qsTr("Spot %1 of %2").arg(retouchPanel.chosen + 1).arg(retouchPanel.spots.length)
                : qsTr("Spots: %1").arg(retouchPanel.spots.length)
        }
        ActionButton {
            objectName: "deleteSpot"
            text: qsTr("Delete")
            Accessible.name: qsTr("Delete spot")
            enabled: retouchPanel.editable && retouchPanel.current !== null
            onClicked: retouchPanel.deleteChosen()
        }
    }
}
