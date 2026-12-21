import QtQuick
import QtQuick.Controls

// The app's menu; its entries are AppMenuItems.
Menu {
    topPadding: theme.spacing.xs
    bottomPadding: theme.spacing.xs
    delegate: AppMenuItem {}
    background: Rectangle {
        implicitWidth: 220
        implicitHeight: 32
        radius: theme.radii.control
        color: theme.surface.menu
        border.color: theme.border.control
    }
}
