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
    // The catalog's watch folders (issue #240).
    signal showWatchFolders()

    spacing: 12
    // The room the toolbar is given: once its row is too wide, the toolbar itself would be as wide.
    readonly property real room: parent ? parent.width : width
    // The actions' row with all of them on the bar, whether or not they are collapsed now.
    readonly property real fullWidth: {
        const shown = [libraryToggle, importButton, folderButton, shortcutsButton, exportButton]
        if (backend.catalogEnabled)
            shown.push(catalogButton)
        if (toolbar.showLibrary)
            shown.push(exportShownButton)
        let width = (shown.length - 1) * toolbar.spacing
        // Each laid out at a whole pixel, rounded up.
        for (const button of shown)
            width += Math.ceil(button.implicitWidth)
        return width
    }
    // Where the whole row doesn't fit, the less-used actions go in More (issue #177), so the
    // content below stays within the window.
    // The spacer before the actions adds a spacing even when the title is hidden.
    readonly property bool collapsed: !toolbar.cropping && toolbar.room < toolbar.fullWidth + toolbar.spacing

    // The title gives way first, whenever the whole row needs its room.
    Label {
        id: title
        objectName: "appTitle"
        text: "Photo Lab"
        font.pixelSize: 25
        font.weight: Font.DemiBold
        visible: toolbar.room >= implicitWidth + 2 * toolbar.spacing
                 + (toolbar.cropping ? actions.implicitWidth : toolbar.fullWidth)
    }
    Item { Layout.fillWidth: true }
    RowLayout {
        id: actions
        spacing: toolbar.spacing
        // While cropping only Shortcuts can act: the rest step aside, so the toolbar fits the
        // narrowest window and the crop tools beside the photo stay within it (issue #173).
        ActionButton {
            id: libraryToggle
            objectName: "libraryToggle"
            visible: !toolbar.cropping
            text: toolbar.showLibrary ? qsTr("Detail") : qsTr("Library")
            enabled: toolbar.canSwitchView
            onClicked: toolbar.toggleLibrary()
        }
        ActionButton {
            id: importButton
            objectName: "importButton"
            text: qsTr("Import")
            visible: !toolbar.cropping
            enabled: toolbar.canImport
            onClicked: toolbar.importPhotos()
        }
        ActionButton {
            id: folderButton
            objectName: "importFolderButton"
            text: qsTr("Import folder")
            visible: !toolbar.cropping && !toolbar.collapsed
            enabled: toolbar.canImport
            onClicked: backend.chooseImportFolder()
        }
        ActionButton {
            id: catalogButton
            objectName: "catalogButton"
            text: qsTr("Catalog")
            visible: backend.catalogEnabled && !toolbar.cropping && !toolbar.collapsed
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
                MenuItem {
                    objectName: "catalogWatchFolders"
                    text: qsTr("Watch folders…")
                    enabled: !backend.catalogLoadError
                    onTriggered: toolbar.showWatchFolders()
                }
            }
        }
        ActionButton {
            id: shortcutsButton
            objectName: "shortcutsButton"
            text: qsTr("Shortcuts")
            visible: !toolbar.collapsed
            onClicked: toolbar.showShortcuts()
        }
        ActionButton {
            id: moreButton
            objectName: "moreActions"
            text: qsTr("More")
            visible: toolbar.collapsed
            onClicked: moreMenu.open()
            Menu {
                id: moreMenu
                objectName: "moreMenu"
                y: moreButton.height
                MenuItem {
                    objectName: "moreImportFolder"
                    text: qsTr("Import folder")
                    enabled: toolbar.canImport
                    onTriggered: backend.chooseImportFolder()
                }
                // Hidden items take no room in the menu.
                MenuItem {
                    objectName: "moreBackUpCatalog"
                    text: qsTr("Back up catalog…")
                    visible: backend.catalogEnabled
                    height: visible ? implicitHeight : 0
                    enabled: !backend.busy && backend.canBackupCatalog
                    onTriggered: backend.chooseCatalogBackupDestination()
                }
                MenuItem {
                    objectName: "moreRestoreCatalog"
                    text: qsTr("Restore catalog…")
                    visible: backend.catalogEnabled
                    height: visible ? implicitHeight : 0
                    enabled: !backend.busy && backend.canRestoreCatalog
                    onTriggered: backend.chooseCatalogBackupSource()
                }
                MenuItem {
                    objectName: "moreWatchFolders"
                    text: qsTr("Watch folders…")
                    visible: backend.catalogEnabled
                    height: visible ? implicitHeight : 0
                    enabled: !backend.catalogLoadError
                    onTriggered: toolbar.showWatchFolders()
                }
                MenuItem {
                    objectName: "moreShortcuts"
                    text: qsTr("Shortcuts")
                    onTriggered: toolbar.showShortcuts()
                }
            }
        }
        ActionButton {
            id: exportShownButton
            objectName: "exportShownPhotos"
            text: qsTr("Export shown")
            visible: toolbar.showLibrary
            enabled: !backend.busy
            onClicked: toolbar.exportShown()
        }
        ActionButton {
            id: exportButton
            objectName: "exportButton"
            text: qsTr("Export")
            visible: !toolbar.cropping
            highlighted: true
            enabled: toolbar.canEdit && !backend.busy && !toolbar.cropping
            onClicked: toolbar.exportPhoto()
        }
    }
}
