import QtQuick
import QtQuick.Controls

// A modal dialog centred over the window, in the app's colours.
Dialog {
    id: dialog
    anchors.centerIn: Overlay.overlay
    readonly property real fittedHeight: Math.min(implicitHeight, Overlay.overlay.height - 24)
    modal: true
    focus: true
    padding: 20
    Overlay.modal: Rectangle { color: theme.surface.scrim }
    header: Label {
        visible: text !== ""
        text: dialog.title
        textFormat: Text.PlainText
        elide: Text.ElideRight
        font.pixelSize: theme.fontSize.heading
        font.weight: theme.fontWeight.strong
        padding: 20
        bottomPadding: 0
    }
    footer: DialogButtons { visible: count > 0 }
    background: Rectangle {
        color: theme.surface.dialog
        border.color: theme.border.subtle
        radius: theme.radii.dialog
    }
}
