import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Chooses which settings a paste copies (issue #15): a checkbox per group of fields. The choice
// lasts for the session; rotation and crop start unchecked, so each photo keeps its own framing.
AppDialog {
    id: paste

    // The photos to paste onto; empty pastes onto the open photo.
    property var paths: []
    property alias chosen: groupChoice.chosen

    // The paste ran: changed is how many photos it changed, or -1 when it was refused.
    signal pasted(int changed)

    function openFor(targets) {
        paths = targets
        open()
    }

    implicitWidth: 380
    title: paths.length > 0 ? qsTr("Paste settings (%1)").arg(paths.length) : qsTr("Paste settings")
    footer: DialogButtonBox {
        alignment: Qt.AlignRight
        LayoutMirroring.enabled: paste.rightToLeft
        LayoutMirroring.childrenInherit: true
        ActionButton {
            objectName: "confirmPaste"
            text: qsTr("Paste")
            highlighted: true
            enabled: paste.chosen.length > 0
            onClicked: {
                const changed = paste.paths.length > 0 ? backend.pasteSettings(paste.paths, paste.chosen)
                                                       : backend.pasteToCurrent(paste.chosen)
                paste.close()
                paste.pasted(changed)
            }
        }
        ActionButton { text: qsTr("Cancel"); onClicked: paste.close() }
    }
    contentItem: SettingsGroups {
        id: groupChoice
        LayoutMirroring.enabled: paste.rightToLeft
        LayoutMirroring.childrenInherit: true
    }
}
