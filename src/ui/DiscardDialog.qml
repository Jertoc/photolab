import QtQuick
import QtQuick.Controls

// Asks before quitting with unexported edits when no catalog keeps them.
AppDialog {
    id: discard

    // The user chose to quit and lose the edits.
    signal discardConfirmed()

    implicitWidth: 360
    title: qsTr("Discard unexported edits?")
    footer: DialogButtonBox {
        alignment: Qt.AlignRight
        LayoutMirroring.enabled: discard.rightToLeft
        LayoutMirroring.childrenInherit: true
        ActionButton {
            text: qsTr("Discard")
            onClicked: {
                discard.close()
                discard.discardConfirmed()
            }
        }
        ActionButton { text: qsTr("Cancel"); onClicked: discard.close() }
    }
    contentItem: Label {
        wrapMode: Text.Wrap
        LayoutMirroring.enabled: discard.rightToLeft
        text: qsTr("Your edits are kept for this session. Export any photos you want to keep before quitting.")
    }
}
