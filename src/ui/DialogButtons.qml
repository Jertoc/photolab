import QtQuick
import QtQuick.Controls

// The row of buttons at the foot of an AppDialog.
DialogButtonBox {
    alignment: Qt.AlignRight
    padding: theme.spacing.l
    spacing: theme.spacing.m
    delegate: ActionButton {}
    // The dialog's own background, with its corners, shows through.
    background: Item {}
}
