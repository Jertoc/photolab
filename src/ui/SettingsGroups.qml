import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Checkboxes for the groups of settings a paste or an edit preset takes (issue #15), with All and None.
ColumnLayout {
    id: groups
    // For an edit preset: only the groups a preset can hold (no camera profile, issue #144).
    property bool forPresets: false
    readonly property var offered: backend.pasteGroups.filter(group => !forPresets || group.inPresets)
    // The chosen group keys: at first all but Rotation and Crop, so each photo keeps its framing, and
    // the camera profile, which belongs to one camera.
    property var chosen: offered.map(group => group.key).filter(key => key !== "rotation" && key !== "geometry" && key !== "crop"
                                                                     && key !== "cameraProfile")
    // Prefixes the checkboxes' object names, for tests.
    property string namePrefix: "pasteGroup_"

    spacing: 0
    RowLayout {
        Button {
            text: qsTr("All")
            flat: true
            onClicked: groups.chosen = groups.offered.map(group => group.key)
        }
        Button {
            text: qsTr("None")
            flat: true
            onClicked: groups.chosen = []
        }
    }
    GridLayout {
        columns: 2
        columnSpacing: 8
        rowSpacing: 0
        Repeater {
            model: groups.offered
            CheckBox {
                required property var modelData
                objectName: groups.namePrefix + modelData.key
                text: qsTranslate("editfields", modelData.label)
                checked: groups.chosen.includes(modelData.key)
                onToggled: groups.chosen = checked ? [...groups.chosen, modelData.key]
                                                   : groups.chosen.filter(key => key !== modelData.key)
            }
        }
    }
}
