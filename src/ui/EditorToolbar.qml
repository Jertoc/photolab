import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The top bar (issue #254): the app's name, the switch between the Library and Develop modules, and the
// window's main actions: import, catalog, help, settings, export.
RowLayout {
    id: toolbar
    property bool showLibrary: false
    property bool canSwitchView: false
    property bool canImport: false
    property bool canEdit: false
    property bool cropping: false

    signal openLibrary()
    signal openDevelop()
    signal importPhotos()
    signal exportPhoto()
    signal exportShown()
    signal showShortcuts()
    // The catalog's watch folders (issue #240).
    signal showWatchFolders()
    // Scheduled catalog backups (issue #243).
    signal showBackupSchedule()
    // Whether another catalog may be opened now (issue #243): not while photos are copied or exported.
    readonly property bool canSwitchCatalog: backend.canSwitchCatalog && !backend.batchExportActive
                                             && !backend.copyImportActive && !backend.autoMaskRunning
                                             && !backend.depthRunning

    spacing: 12
    // The room the toolbar is given: once its row is too wide, the toolbar itself would be as wide.
    readonly property real room: parent ? parent.width : width
    // The actions' row with all of them on the bar, whether or not they are collapsed now.
    readonly property real fullWidth: {
        const shown = [libraryButton, developButton, importButton, folderButton, shortcutsButton, settingsButton, exportButton]
        if (backend.catalogEnabled)
            shown.push(catalogButton)
        if (toolbar.showLibrary)
            shown.push(exportShownButton)
        // The two modules sit closer together.
        let width = (shown.length - 2) * toolbar.spacing + modules.spacing
        // Each laid out at a whole pixel, rounded up.
        for (const button of shown)
            width += Math.ceil(button.implicitWidth)
        return width
    }
    // Where the whole row doesn't fit, the less-used actions go in More (issue #177), so the
    // content below stays within the window.
    // The spacer before the actions adds a spacing even when the title is hidden.
    readonly property bool collapsed: !toolbar.cropping && toolbar.room < toolbar.fullWidth + toolbar.spacing

    component BarButton: ActionButton { horizontalPadding: 16 }
    // One of the two modules. The open one is marked by its color, its underline, and its state.
    component ModuleButton: ActionButton {
        id: module
        property bool current: false
        chosen: current
        horizontalPadding: 16
        enabled: toolbar.canSwitchView
        Accessible.role: Accessible.PageTab
        Accessible.selected: current
        contentItem: Label {
            text: module.text
            color: module.ink
            font.weight: module.current ? theme.fontWeight.strong : theme.fontWeight.regular
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            Rectangle {
                anchors.horizontalCenter: parent.horizontalCenter
                anchors.bottom: parent.bottom
                width: parent.contentWidth
                height: 2
                visible: module.current
                color: parent.color
            }
        }
    }
    // The catalogs opened before, under Catalog and under More alike.
    component RecentMenu: AppMenu {
        id: recentMenu
        title: qsTr("Recent catalogs")
        enabled: toolbar.canSwitchCatalog && backend.recentCatalogs.length > 1
        Instantiator {
            model: backend.recentCatalogs
            delegate: AppMenuItem {
                required property var modelData
                text: modelData.current ? qsTr("%1 (open)").arg(modelData.path)
                    : modelData.missing ? qsTr("%1 (missing)").arg(modelData.path) : modelData.path
                enabled: !modelData.current && !modelData.missing
                onTriggered: backend.openCatalogPath(modelData.path)
            }
            onObjectAdded: (index, object) => recentMenu.insertItem(index, object)
            onObjectRemoved: (index, object) => recentMenu.removeItem(object)
        }
    }
    // Off unless chosen (issue #253): the desktop's colours and corners in place of Photo Lab's own.
    component FollowOmarchyItem: AppMenuItem {
        text: qsTr("Follow Omarchy theme")
        checkable: true
        checked: theme.followOmarchyTheme
        onTriggered: theme.followOmarchyTheme = checked
    }
    // Every motion of the interface at once (issue #255).
    component ReduceMotionItem: AppMenuItem {
        text: theme.motionOffByEnvironment ? qsTr("Reduce motion (set at startup)") : qsTr("Reduce motion")
        checkable: true
        checked: theme.reduceMotion || theme.motionOffByEnvironment
        enabled: !theme.motionOffByEnvironment
        onTriggered: theme.reduceMotion = checked
    }

    // The title gives way first, whenever the whole row needs its room.
    Label {
        id: title
        objectName: "appTitle"
        text: "Photo Lab"
        font.pixelSize: theme.fontSize.title
        font.weight: theme.fontWeight.strong
        visible: toolbar.room >= implicitWidth + 2 * toolbar.spacing
                 + (toolbar.cropping ? actions.implicitWidth : toolbar.fullWidth)
    }
    // Beside the name, so it stays put while the actions change with the module.
    RowLayout {
        id: modules
        objectName: "moduleSwitcher"
        visible: !toolbar.cropping
        spacing: theme.spacing.xs
        Accessible.role: Accessible.PageTabList
        Accessible.name: qsTr("Modules")
        ModuleButton {
            id: libraryButton
            objectName: "libraryModule"
            text: qsTr("Library")
            current: toolbar.showLibrary
            onClicked: toolbar.openLibrary()
        }
        ModuleButton {
            id: developButton
            objectName: "developModule"
            text: qsTr("Develop")
            current: !toolbar.showLibrary
            onClicked: toolbar.openDevelop()
        }
    }
    Item { Layout.fillWidth: true }
    RowLayout {
        id: actions
        spacing: toolbar.spacing
        // While cropping only Shortcuts can act: the rest step aside, so the toolbar fits the
        // narrowest window and the crop tools beside the photo stay within it (issue #173).
        BarButton {
            id: importButton
            objectName: "importButton"
            text: qsTr("Import")
            visible: !toolbar.cropping
            enabled: toolbar.canImport
            onClicked: toolbar.importPhotos()
        }
        BarButton {
            id: folderButton
            objectName: "importFolderButton"
            text: qsTr("Import folder")
            visible: !toolbar.cropping && !toolbar.collapsed
            enabled: toolbar.canImport
            onClicked: backend.chooseImportFolder()
        }
        BarButton {
            id: catalogButton
            objectName: "catalogButton"
            text: qsTr("Catalog")
            visible: backend.catalogEnabled && !toolbar.cropping && !toolbar.collapsed
            enabled: !backend.busy && !toolbar.cropping
            onClicked: catalogMenu.open()
            AppMenu {
                id: catalogMenu
                objectName: "catalogMenu"
                y: catalogButton.height
                // Multiple catalogs (issue #243): the open one, a new or another one, and recent ones.
                AppMenuItem {
                    objectName: "catalogOpenName"
                    text: qsTr("Open: %1").arg(backend.catalogPath.split("/").pop())
                    enabled: false
                }
                AppMenuItem {
                    objectName: "catalogNew"
                    text: qsTr("New catalog…")
                    enabled: toolbar.canSwitchCatalog
                    onTriggered: backend.chooseNewCatalog()
                }
                AppMenuItem {
                    objectName: "catalogOpen"
                    text: qsTr("Open catalog…")
                    enabled: toolbar.canSwitchCatalog
                    onTriggered: backend.chooseCatalogToOpen()
                }
                RecentMenu { objectName: "catalogRecent" }
                AppSeparator {}
                AppMenuItem {
                    objectName: "catalogBackup"
                    text: qsTr("Back up catalog…")
                    enabled: backend.canBackupCatalog
                    onTriggered: backend.chooseCatalogBackupDestination()
                }
                AppMenuItem {
                    objectName: "catalogRestore"
                    text: qsTr("Restore catalog…")
                    enabled: backend.canRestoreCatalog
                    onTriggered: backend.chooseCatalogBackupSource()
                }
                AppMenuItem {
                    objectName: "catalogBackupSchedule"
                    text: qsTr("Scheduled backups…")
                    onTriggered: toolbar.showBackupSchedule()
                }
                AppMenuItem {
                    objectName: "catalogWatchFolders"
                    text: qsTr("Watch folders…")
                    enabled: !backend.catalogLoadError
                    onTriggered: toolbar.showWatchFolders()
                }
            }
        }
        BarButton {
            id: shortcutsButton
            objectName: "shortcutsButton"
            text: qsTr("Shortcuts")
            visible: !toolbar.collapsed
            onClicked: toolbar.showShortcuts()
        }
        IconButton {
            id: settingsButton
            objectName: "settingsButton"
            iconName: "settings"
            Accessible.name: qsTr("Settings")
            visible: !toolbar.cropping && !toolbar.collapsed
            onClicked: settingsMenu.open()
            AppMenu {
                id: settingsMenu
                objectName: "settingsMenu"
                y: settingsButton.height
                width: 280
                FollowOmarchyItem { objectName: "followOmarchyTheme" }
                ReduceMotionItem { objectName: "reduceMotion" }
            }
        }
        BarButton {
            id: moreButton
            objectName: "moreActions"
            text: qsTr("More")
            visible: toolbar.collapsed
            onClicked: moreMenu.open()
            AppMenu {
                id: moreMenu
                objectName: "moreMenu"
                y: moreButton.height
                width: 280
                AppMenuItem {
                    objectName: "moreImportFolder"
                    text: qsTr("Import folder")
                    enabled: toolbar.canImport
                    onTriggered: backend.chooseImportFolder()
                }
                // Hidden items take no room in the menu.
                AppMenuItem {
                    objectName: "moreNewCatalog"
                    text: qsTr("New catalog…")
                    visible: backend.catalogEnabled
                    height: visible ? implicitHeight : 0
                    enabled: toolbar.canSwitchCatalog
                    onTriggered: backend.chooseNewCatalog()
                }
                AppMenuItem {
                    objectName: "moreOpenCatalog"
                    text: qsTr("Open catalog…")
                    visible: backend.catalogEnabled
                    height: visible ? implicitHeight : 0
                    enabled: toolbar.canSwitchCatalog
                    onTriggered: backend.chooseCatalogToOpen()
                }
                RecentMenu { objectName: "moreRecentCatalogs" }
                AppMenuItem {
                    objectName: "moreBackUpCatalog"
                    text: qsTr("Back up catalog…")
                    visible: backend.catalogEnabled
                    height: visible ? implicitHeight : 0
                    enabled: !backend.busy && backend.canBackupCatalog
                    onTriggered: backend.chooseCatalogBackupDestination()
                }
                AppMenuItem {
                    objectName: "moreRestoreCatalog"
                    text: qsTr("Restore catalog…")
                    visible: backend.catalogEnabled
                    height: visible ? implicitHeight : 0
                    enabled: !backend.busy && backend.canRestoreCatalog
                    onTriggered: backend.chooseCatalogBackupSource()
                }
                AppMenuItem {
                    objectName: "moreBackupSchedule"
                    text: qsTr("Scheduled backups…")
                    visible: backend.catalogEnabled
                    height: visible ? implicitHeight : 0
                    onTriggered: toolbar.showBackupSchedule()
                }
                AppMenuItem {
                    objectName: "moreWatchFolders"
                    text: qsTr("Watch folders…")
                    visible: backend.catalogEnabled
                    height: visible ? implicitHeight : 0
                    enabled: !backend.catalogLoadError
                    onTriggered: toolbar.showWatchFolders()
                }
                AppMenuItem {
                    objectName: "moreShortcuts"
                    text: qsTr("Shortcuts")
                    onTriggered: toolbar.showShortcuts()
                }
                FollowOmarchyItem { objectName: "moreFollowOmarchyTheme" }
                ReduceMotionItem { objectName: "moreReduceMotion" }
            }
        }
        BarButton {
            id: exportShownButton
            objectName: "exportShownPhotos"
            text: qsTr("Export shown")
            visible: toolbar.showLibrary
            enabled: !backend.busy
            onClicked: toolbar.exportShown()
        }
        BarButton {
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
