import QtQuick
import QtQuick.Controls

// Asks before quitting with catalog changes that could not be saved.
AppDialog {
    id: catalogQuit

    // The user chose to quit and lose the changes.
    signal discardConfirmed()
    // The user chose to quit once the catalog saves.
    signal retrySaveRequested()

    implicitWidth: 380
    title: qsTr("Quit without saving catalog changes?")
    footer: DialogButtonBox {
        alignment: Qt.AlignRight
        LayoutMirroring.enabled: catalogQuit.rightToLeft
        LayoutMirroring.childrenInherit: true
        ActionButton {
            text: qsTr("Discard")
            onClicked: {
                catalogQuit.close()
                catalogQuit.discardConfirmed()
            }
        }
        ActionButton {
            text: qsTr("Retry save")
            onClicked: {
                catalogQuit.close()
                catalogQuit.retrySaveRequested()
            }
        }
        ActionButton { text: qsTr("Cancel"); onClicked: catalogQuit.close() }
    }
}
