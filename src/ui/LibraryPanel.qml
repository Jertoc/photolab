import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The library's left panel (issue #254): what the grid shows, chosen from the photos' folders, the
// albums, or the collections, with the actions for each below its list.
Rectangle {
    id: panel
    required property var editor
    readonly property var libraryModel: editor.libraryModel
    // Entries for SourceList: the albums made by hand, and the Quick Collection with the smart ones.
    property var albums: []
    property var collections: []
    // The photo the grid is on can go into an album.
    property bool canAddPhoto: false
    readonly property alias hideButton: heading.hideButton

    signal hide()
    signal folderChosen(string folder)
    signal albumChosen(string id)
    signal newAlbum()
    signal addToAlbum()
    signal removeFromAlbum()
    signal newFolder()
    signal renameFolder()
    signal moveFolder()

    // A smart collection's photos follow its rule, so none is taken out by hand.
    readonly property bool canRemovePhoto: editor.activeAlbum !== ""
        && [...albums, ...collections].some(entry => entry.id === editor.activeAlbum && !entry.rule)

    component PanelButton: ActionButton {
        Layout.fillWidth: true
        horizontalPadding: 3
    }

    radius: theme.radii.control
    border.color: theme.border.subtle
    color: theme.surface.panel

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: theme.spacing.m
        anchors.rightMargin: theme.spacing.xs
        spacing: theme.spacing.s

        PanelHeader {
            id: heading
            Layout.fillWidth: true
            Layout.rightMargin: theme.spacing.s
            title: qsTr("Sources")
            buttonName: "hideLibraryPanel"
            onHide: panel.hide()
        }
        PanelScroll {
            id: scroll
            objectName: "libraryPanelScroll"
            Layout.fillWidth: true
            Layout.fillHeight: true

            ColumnLayout {
                width: scroll.innerWidth
                spacing: theme.spacing.s

                PanelSection {
                    sectionName: "folders"
                    title: qsTr("Folders")
                    SourceList {
                        objectName: "libraryFolders"
                        Accessible.name: qsTr("Folders")
                        entries: [{id: "", text: qsTr("All photos")}].concat(panel.libraryModel.folders.map(folder => {
                            const cut = folder.lastIndexOf("/")
                            return {id: folder, text: folder.slice(cut + 1) || folder,
                                    detail: folder.slice(0, Math.max(0, cut)), name: folder}
                        }))
                        // An album or a collection shows its photos from every folder.
                        chosen: panel.editor.activeAlbum === "" ? panel.libraryModel.folder : "\n"
                        onChose: index => panel.folderChosen(entries[index].id)
                    }
                    // The chosen folder on disk (issue #232): a new folder inside it, or it renamed or moved.
                    PanelButton {
                        objectName: "newLibraryFolder"
                        text: qsTr("New folder…")
                        enabled: panel.folderActive && panel.editor.catalogEnabled && !panel.editor.catalogTransfer
                        onClicked: panel.newFolder()
                    }
                    PanelButton {
                        objectName: "renameLibraryFolder"
                        text: qsTr("Rename folder…")
                        enabled: panel.folderActive && panel.editor.canBackupCatalog
                        onClicked: panel.renameFolder()
                    }
                    PanelButton {
                        objectName: "moveLibraryFolder"
                        text: qsTr("Move folder…")
                        enabled: panel.folderActive && panel.editor.canBackupCatalog
                        onClicked: panel.moveFolder()
                    }
                }
                PanelSection {
                    sectionName: "albums"
                    title: qsTr("Albums")
                    Label {
                        Layout.fillWidth: true
                        visible: panel.albums.length === 0
                        text: qsTr("No albums yet.")
                        wrapMode: Text.Wrap
                        color: theme.text.secondary
                    }
                    SourceList {
                        objectName: "libraryAlbums"
                        Accessible.name: qsTr("Albums")
                        entries: panel.albums
                        chosen: panel.editor.activeAlbum || "\n"
                        onChose: index => panel.albumChosen(entries[index].id)
                    }
                    PanelButton {
                        objectName: "createLibraryAlbum"
                        text: qsTr("New album")
                        enabled: panel.editor.catalogEnabled && !panel.editor.catalogTransfer
                        onClicked: panel.newAlbum()
                    }
                    PanelButton {
                        objectName: "addLibraryPhotoToAlbum"
                        text: qsTr("Add to album")
                        enabled: panel.canAddPhoto
                        onClicked: panel.addToAlbum()
                    }
                }
                PanelSection {
                    sectionName: "collections"
                    title: qsTr("Collections")
                    SourceList {
                        objectName: "libraryCollections"
                        Accessible.name: qsTr("Collections")
                        entries: panel.collections
                        chosen: panel.editor.activeAlbum || "\n"
                        onChose: index => panel.albumChosen(entries[index].id)
                    }
                    Label {
                        Layout.fillWidth: true
                        text: qsTr("Save a smart collection from the library's Filters.")
                        wrapMode: Text.Wrap
                        color: theme.text.secondary
                    }
                }
            }
        }
        // For the shown album or the Quick Collection, whichever section is expanded.
        PanelButton {
            objectName: "removeLibraryPhotoFromAlbum"
            Layout.rightMargin: theme.spacing.s
            text: qsTr("Remove from album")
            visible: panel.canRemovePhoto
            enabled: panel.canCull
            onClicked: panel.removeFromAlbum()
        }
    }
    // The grid is on a photo that can be changed.
    property bool canCull: false
    readonly property bool folderActive: editor.activeAlbum === "" && libraryModel.folder !== ""
}
