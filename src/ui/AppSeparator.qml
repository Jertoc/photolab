import QtQuick
import QtQuick.Controls

// A line between groups, in a menu or a dialog.
MenuSeparator {
    topPadding: theme.spacing.s
    bottomPadding: theme.spacing.s
    horizontalPadding: 0
    contentItem: Rectangle {
        implicitWidth: 180
        implicitHeight: 1
        color: theme.border.subtle
    }
}
