import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The title and the window's main actions: view switch, import, catalog, help, export.
RowLayout {
    id: toolbar
    property bool showLibrary: false
    property bool canSwitchView: false
    property bool canImport: false
    property bool canEdit: false
    property bool cropping: false

    signal toggleLibrary()
    signal importPhotos()
    signal exportPhoto()
    signal exportShown()
    signal showShortcuts()

    spacing: 12
    Label { text: "Photo Lab"; font.pixelSize: 25; font.weight: Font.DemiBold }
    Item { Layout.fillWidth: true }
    ActionButton {
        objectName: "libraryToggle"
        text: toolbar.showLibrary ? qsTr("Detail") : qsTr("Library")
        enabled: toolbar.canSwitchView
        onClicked: toolbar.toggleLibrary()
    }
    ActionButton { text: qsTr("Import"); enabled: toolbar.canImport; onClicked: toolbar.importPhotos() }
    ActionButton {
        text: qsTr("Import folder")
        enabled: toolbar.canImport
        onClicked: backend.chooseImportFolder()
    }
    ActionButton {
        id: catalogButton
        text: qsTr("Catalog")
        visible: backend.catalogEnabled
        enabled: !backend.busy && !toolbar.cropping
        onClicked: catalogMenu.open()
        Menu {
            id: catalogMenu
            y: catalogButton.height
            MenuItem {
                text: qsTr("Back up catalog…")
                enabled: backend.canBackupCatalog
                onTriggered: backend.chooseCatalogBackupDestination()
            }
            MenuItem {
                text: qsTr("Restore catalog…")
                enabled: backend.canRestoreCatalog
                onTriggered: backend.chooseCatalogBackupSource()
            }
        }
    }
    ActionButton { text: qsTr("Shortcuts"); onClicked: toolbar.showShortcuts() }
    ActionButton {
        objectName: "exportShownPhotos"
        text: qsTr("Export shown")
        visible: toolbar.showLibrary
        enabled: !backend.busy
        onClicked: toolbar.exportShown()
    }
    ActionButton {
        text: qsTr("Export")
        highlighted: true
        enabled: toolbar.canEdit && !backend.busy && !toolbar.cropping
        onClicked: toolbar.exportPhoto()
    }
}
