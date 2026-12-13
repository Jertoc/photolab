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
    // The title gives way when the actions need its room, as long words do in a narrow window
    // (issue #173), so the content below stays within the window.
    Label {
        id: title
        objectName: "appTitle"
        text: "Photo Lab"
        font.pixelSize: 25
        font.weight: Font.DemiBold
        // Measured against the room it is given: once too wide, the toolbar itself would be as wide.
        visible: (toolbar.parent ? toolbar.parent.width : toolbar.width) >= implicitWidth + 2 * toolbar.spacing + actions.implicitWidth
    }
    Item { Layout.fillWidth: true }
    RowLayout {
        id: actions
        spacing: toolbar.spacing
        // While cropping only Shortcuts can act: the rest step aside, so the toolbar fits the
        // narrowest window and the crop tools beside the photo stay within it (issue #173).
        ActionButton {
            objectName: "libraryToggle"
            visible: !toolbar.cropping
            text: toolbar.showLibrary ? qsTr("Detail") : qsTr("Library")
            enabled: toolbar.canSwitchView
            onClicked: toolbar.toggleLibrary()
        }
        ActionButton { text: qsTr("Import"); visible: !toolbar.cropping; enabled: toolbar.canImport; onClicked: toolbar.importPhotos() }
        ActionButton {
            text: qsTr("Import folder")
            visible: !toolbar.cropping
            enabled: toolbar.canImport
            onClicked: backend.chooseImportFolder()
        }
        ActionButton {
            id: catalogButton
            text: qsTr("Catalog")
            visible: backend.catalogEnabled && !toolbar.cropping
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
            visible: !toolbar.cropping
            highlighted: true
            enabled: toolbar.canEdit && !backend.busy && !toolbar.cropping
            onClicked: toolbar.exportPhoto()
        }
    }
}
