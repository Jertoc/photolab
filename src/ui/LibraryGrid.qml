pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: library
    required property var editor
    readonly property var libraryModel: editor.libraryModel
    required property color panelColor
    required property color borderColor
    required property color accentColor
    required property real cornerRadius
    signal photoActivated(int sourceRow)
    // Paste copied settings onto the marked photos, or undo the last paste (issue #15).
    signal pasteToMarked()
    signal presetsToMarked()
    signal undoPaste()
    // A virtual copy of each marked photo (issue #16).
    signal copyMarked()

    property var reviewKeys: []
    property string reviewMode: ""
    readonly property string currentKey: grid.currentItem?.photoKey ?? ""
    readonly property bool currentMarked: reviewKeys.includes(currentKey)
    readonly property bool reviewing: reviewMode !== ""
    readonly property bool albumDialogOpen: newAlbum.visible || addToAlbum.visible

    function toggleReviewKey() {
        if (currentKey === "")
            return
        reviewKeys = currentMarked ? reviewKeys.filter(key => key !== currentKey)
                                    : [...reviewKeys, currentKey]
        focusGrid()
    }

    function openReview(mode) {
        if (mode === "compare" ? reviewKeys.length !== 2 : reviewKeys.length < 2)
            return
        rememberPosition()
        reviewMode = mode
    }

    function closeReview() {
        if (reviewMode === "compare")
            editor.setCompareKeys([])
        reviewMode = ""
        Qt.callLater(restorePosition)
    }

    onVisibleChanged: {
        if (visible)
            Qt.callLater(restorePosition)
        else {
            newAlbum.close()
            addToAlbum.close()
            if (reviewing)
                closeReview()
        }
    }

    property string focusedKey: ""
    property real savedOffset: 0
    readonly property int currentSourceRow: grid.currentItem?.sourceRow ?? -1
    readonly property var albumChoices: editor.albums.filter(album => !album.smart).map(album => ({
        id: album.id,
        text: album.quick ? qsTr("Quick Collection") : album.name
    }))
    readonly property var smartChoices: editor.albums.filter(album => album.smart).map(album => ({
        id: album.id, text: qsTr("Smart: %1").arg(album.name), rule: album
    }))
    readonly property var libraryChoices: [{id: "", text: qsTr("All photos")}].concat(albumChoices, smartChoices)
    readonly property var activeSmart: smartChoices.find(collection => collection.id === editor.activeAlbum)
    property bool displayedSmartRule: false
    property int stackRevision: 0
    readonly property bool stackMode: editor.activeAlbum === "" && libraryModel.folder === "" &&
        searchField.text.trim() === "" && !filtersActive && sortPicker.currentIndex === 0
    readonly property var currentStack: {
        const revision = stackRevision
        return editor.photoStack(currentSourceRow)
    }
    readonly property bool canStackMarked: {
        const revision = stackRevision
        return stackMode && !editor.catalogTransfer && reviewKeys.length >= 2 && editor.canCreateStack(reviewKeys)
    }

    onActiveSmartChanged: {
        if (!searchField)
            return
        if (!activeSmart && !displayedSmartRule)
            return
        const rule = activeSmart?.rule
        searchField.text = rule?.search ?? ""
        keywordFilter.text = (rule?.keywords ?? []).join(", ")
        ratingFilter.currentIndex = rule?.rating ?? 0
        flagFilter.currentIndex = [2, 1, -1, 0].indexOf(rule?.flag ?? 2)
        labelFilter.currentIndex = (rule?.label ?? -1) + 1
        sortPicker.currentIndex = rule?.order ?? 0
        searchDelay.stop()
        displayedSmartRule = Boolean(rule)
    }

    readonly property bool editingSearch: searchField.activeFocus || keywordFilter.activeFocus
    property bool showFilters: false
    // The keyword filter's names: separated by commas, as in the Info tab.
    readonly property var filterKeywords: keywordFilter.text.split(/[,\u060c]/).map(name => name.trim())
        .filter(name => name !== "")
    readonly property bool filtersActive: ratingFilter.currentIndex > 0 ||
        flagFilter.currentIndex > 0 || labelFilter.currentIndex > 0 || filterKeywords.length > 0

    function applyFilters() {
        searchDelay.stop()
        if (activeSmart)
            return
        const key = currentKey
        libraryModel.setLibraryFilter(searchField.text, ratingFilter.currentIndex,
                                      [2, 1, -1, 0][flagFilter.currentIndex],
                                      labelFilter.currentIndex - 1, sortPicker.currentIndex, filterKeywords)
        grid.forceLayout()
        const row = libraryModel.rowForKey(key)
        grid.currentIndex = row >= 0 ? row : grid.count > 0 ? 0 : -1
        if (grid.currentIndex >= 0)
            grid.positionViewAtIndex(grid.currentIndex, GridView.Contain)
    }

    function switchAlbum(id) {
        editor.selectAlbum(id)
        focusedKey = ""
        savedOffset = 0
        restorePosition()
    }

    // Why the last remove or undo was refused; empty after one that worked.
    property string fileMessage: ""

    LibraryFileDialogs {
        id: fileDialogs
        editor: library.editor
        onClosed: library.focusGrid()
    }

    Connections {
        target: library.editor
        // The photos that went to the trash are no longer marked.
        function onFileOperationFinished(operation, error) {
            if (operation === "delete" && error === "")
                library.reviewKeys = []
        }
        function onFileUndoChanged() { library.fileMessage = "" }
    }

    Dialog {
        id: newAlbum
        objectName: "newAlbumDialog"
        property bool creatingSmart: false
        title: creatingSmart ? qsTr("Save smart collection") : qsTr("New album")
        modal: true
        standardButtons: Dialog.Ok | Dialog.Cancel
        anchors.centerIn: parent
        onOpened: {
            albumName.clear()
            albumName.forceActiveFocus()
        }
        onAccepted: {
            if (creatingSmart)
                library.editor.createSmartCollection(albumName.text)
            else
                library.editor.createAlbum(albumName.text)
            library.focusGrid()
        }
        onRejected: library.focusGrid()
        TextField {
            id: albumName
            objectName: "newAlbumName"
            width: 250
            placeholderText: newAlbum.creatingSmart ? qsTr("Collection name") : qsTr("Album name")
            onAccepted: if (text.trim().length > 0) newAlbum.accept()
        }
    }

    Dialog {
        id: addToAlbum
        objectName: "addToAlbumDialog"
        title: qsTr("Add to album")
        modal: true
        standardButtons: Dialog.Ok | Dialog.Cancel
        anchors.centerIn: parent
        property string sourceKey: ""
        onAccepted: {
            library.editor.addPhotoToAlbum(albumDestination.currentValue, library.libraryModel.sourceRowForKey(sourceKey))
            library.focusGrid()
        }
        onRejected: library.focusGrid()
        ComboBox {
            id: albumDestination
            objectName: "albumDestination"
            width: 250
            model: library.albumChoices
            textRole: "text"
            valueRole: "id"
        }
    }
    readonly property bool canCull: currentSourceRow >= 0 && !editor.catalogTransfer
    property int cullingRevision: 0
    readonly property var currentCulling: {
        const revision = cullingRevision
        return editor.photoCulling(currentSourceRow)
    }

    function setCulling(rating, flag, label) {
        if (canCull)
            editor.setPhotoCulling(currentSourceRow, rating, flag, label)
    }

    Connections {
        target: library.editor
        function onAlbumsChanged() { ++library.stackRevision }
        function onPhotoCullingChanged(row) {
            if (row < 0 || row === library.currentSourceRow)
                ++library.cullingRevision
        }
    }

    function focusStackPhoto(key) {
        grid.forceLayout()
        const row = libraryModel.rowForKey(key)
        if (row >= 0) {
            grid.currentIndex = row
            grid.positionViewAtIndex(row, GridView.Contain)
        }
        focusGrid()
    }

    function focusGrid() {
        grid.forceActiveFocus()
    }

    function openPhoto(key) {
        const sourceRow = libraryModel.sourceRowForKey(key)
        if (sourceRow < 0)
            return
        rememberPosition(key)
        photoActivated(sourceRow)
    }

    function rememberPosition(key = libraryModel.keyAt(grid.currentIndex)) {
        focusedKey = key
        savedOffset = grid.contentY - grid.originY
    }

    function restorePosition() {
        if (!visible || reviewing)
            return
        grid.forceLayout()
        const row = libraryModel.rowForKey(focusedKey)
        grid.currentIndex = row < 0 && grid.count > 0 ? 0 : row
        grid.contentY = grid.originY + Math.max(0, Math.min(savedOffset, grid.contentHeight - grid.height))
        focusGrid()
    }

    Connections {
        target: library.libraryModel
        function onModelReset() {
            newAlbum.close()
            addToAlbum.close()
            library.closeReview()
            library.reviewKeys = library.reviewKeys.filter(key => library.libraryModel.sourceRowForKey(key) >= 0)
            if (library.libraryModel.rowForKey(library.focusedKey) < 0) {
                library.focusedKey = ""
                library.savedOffset = 0
            }
            Qt.callLater(library.restorePosition)
        }
    }

    Loader {
        anchors.fill: parent
        active: library.reviewing
        sourceComponent: PhotoReview {
            editor: library.editor
            compare: library.reviewMode === "compare"
            keys: library.reviewKeys
            onBack: library.closeReview()
            onRemovePhoto: function(key) {
                library.reviewKeys = library.reviewKeys.filter(entry => entry !== key)
                if (library.reviewKeys.length === 0)
                    library.closeReview()
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        visible: !library.reviewing

        RowLayout {
            Layout.fillWidth: true
            ComboBox {
                objectName: "libraryAlbum"
                Layout.fillWidth: true
                Accessible.name: qsTr("Albums")
                model: library.libraryChoices
                textRole: "text"
                valueRole: "id"
                currentIndex: Math.max(0, library.libraryChoices.findIndex(album => album.id === library.editor.activeAlbum))
                onActivated: library.switchAlbum(currentValue)
            }
            Button {
                objectName: "createLibraryAlbum"
                text: qsTr("New album")
                enabled: library.editor.catalogEnabled && !library.editor.catalogTransfer
                onClicked: {
                    newAlbum.creatingSmart = false
                    newAlbum.open()
                }
            }
            Button {
                objectName: "addLibraryPhotoToAlbum"
                text: qsTr("Add to album")
                enabled: library.canCull && library.albumChoices.length > 0
                onClicked: {
                    addToAlbum.sourceKey = library.currentKey
                    addToAlbum.open()
                }
            }
            Button {
                objectName: "removeLibraryPhotoFromAlbum"
                text: qsTr("Remove from album")
                visible: library.editor.activeAlbum !== "" && !library.activeSmart
                enabled: library.canCull
                onClicked: {
                    library.editor.removePhotoFromAlbum(library.editor.activeAlbum, library.currentSourceRow)
                    library.focusGrid()
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            visible: library.editor.activeAlbum === ""
            ComboBox {
                id: folderPicker
                objectName: "libraryFolder"
                Layout.fillWidth: true
                Accessible.name: qsTr("Source folder")
                model: [qsTr("All folders")].concat(library.libraryModel.folders)
                currentIndex: Math.max(0, library.libraryModel.folders.indexOf(library.libraryModel.folder) + 1)
                onActivated: function(index) {
                    library.libraryModel.folder = index === 0 ? "" : library.libraryModel.folders[index - 1]
                    library.focusedKey = ""
                    library.savedOffset = 0
                    library.restorePosition()
                }
            }
            // The chosen folder on disk (issue #232): a new folder inside it, or it renamed or moved.
            Button {
                objectName: "newLibraryFolder"
                text: qsTr("New folder…")
                enabled: library.libraryModel.folder !== "" && library.editor.catalogEnabled &&
                         !library.editor.catalogTransfer
                onClicked: fileDialogs.openNewFolder(library.libraryModel.folder)
            }
            Button {
                objectName: "renameLibraryFolder"
                text: qsTr("Rename folder…")
                enabled: library.libraryModel.folder !== "" && library.editor.canBackupCatalog
                onClicked: fileDialogs.openRenameFolder(library.libraryModel.folder)
            }
            Button {
                objectName: "moveLibraryFolder"
                text: qsTr("Move folder…")
                enabled: library.libraryModel.folder !== "" && library.editor.canBackupCatalog
                onClicked: fileDialogs.openMoveFolder(library.libraryModel.folder)
            }
        }

        RowLayout {
            Layout.fillWidth: true
            TextField {
                id: searchField
                objectName: "librarySearch"
                Layout.fillWidth: true
                enabled: !library.activeSmart
                placeholderText: qsTr("Search filenames")
                onTextChanged: searchDelay.restart()
                onAccepted: {
                    library.applyFilters()
                    library.focusGrid()
                }
                Keys.onEscapePressed: library.focusGrid()
                Timer {
                    id: searchDelay
                    interval: 120
                    onTriggered: library.applyFilters()
                }
            }
            ComboBox {
                id: sortPicker
                objectName: "librarySort"
                enabled: !library.activeSmart
                Accessible.name: qsTr("Sort photos")
                model: [qsTr("Library order"), qsTr("Newest imported"), qsTr("Filename"), qsTr("Highest rating")]
                onActivated: { library.applyFilters(); library.focusGrid() }
            }
            Button {
                objectName: "libraryFilterToggle"
                text: qsTr("Filters")
                checkable: true
                checked: library.showFilters
                highlighted: library.filtersActive
                onClicked: {
                    library.showFilters = checked
                    library.focusGrid()
                }
            }
        }

        RowLayout {
            visible: library.showFilters
            Layout.fillWidth: true
            ComboBox {
                id: ratingFilter
                objectName: "libraryRatingFilter"
                enabled: !library.activeSmart
                Accessible.name: qsTr("Minimum rating")
                model: [qsTr("Any rating"), "★", "★★", "★★★", "★★★★", "★★★★★"]
                onActivated: { library.applyFilters(); library.focusGrid() }
            }
            ComboBox {
                id: flagFilter
                objectName: "libraryFlagFilter"
                enabled: !library.activeSmart
                Accessible.name: qsTr("Filter by flag")
                model: [qsTr("Any flag"), qsTr("Picked"), qsTr("Rejected"), qsTr("Unflagged")]
                onActivated: { library.applyFilters(); library.focusGrid() }
            }
            ComboBox {
                id: labelFilter
                objectName: "libraryLabelFilter"
                enabled: !library.activeSmart
                Accessible.name: qsTr("Filter by color label")
                model: [qsTr("Any label")].concat(colorLabelPicker.model)
                onActivated: { library.applyFilters(); library.focusGrid() }
            }
            // Photos must carry every keyword listed, whatever its case or Unicode form.
            TextField {
                id: keywordFilter
                objectName: "libraryKeywordFilter"
                Layout.fillWidth: true
                Layout.minimumWidth: 120
                enabled: !library.activeSmart
                placeholderText: qsTr("Keywords (all must match)")
                Accessible.name: qsTr("Filter by keywords")
                Accessible.description: qsTr("Separate several keywords with commas.")
                onTextChanged: searchDelay.restart()
                onAccepted: {
                    library.applyFilters()
                    library.focusGrid()
                }
                Keys.onEscapePressed: library.focusGrid()
            }
            Button {
                text: qsTr("Clear filters")
                enabled: !library.activeSmart && (library.filtersActive || searchField.text.length > 0)
                onClicked: {
                    searchField.clear()
                    keywordFilter.clear()
                    ratingFilter.currentIndex = 0
                    flagFilter.currentIndex = 0
                    labelFilter.currentIndex = 0
                    library.applyFilters()
                    library.focusGrid()
                }
            }
            Button {
                objectName: "saveSmartCollection"
                text: qsTr("Save smart collection")
                // A smart collection needs at least one condition; the sort order alone is not one.
                enabled: library.editor.catalogEnabled && !library.editor.catalogTransfer &&
                    library.editor.activeAlbum === "" && library.libraryModel.folder === "" &&
                    (library.filtersActive || searchField.text.trim().length > 0)
                onClicked: {
                    library.applyFilters()
                    newAlbum.creatingSmart = true
                    newAlbum.open()
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            ComboBox {
                Accessible.name: qsTr("Rating")
                enabled: library.canCull
                model: [qsTr("Unrated"), "★", "★★", "★★★", "★★★★", "★★★★★"]
                currentIndex: library.currentCulling.rating ?? 0
                onActivated: function(index) {
                    library.setCulling(index, library.currentCulling.flag, library.currentCulling.label)
                    library.focusGrid()
                }
            }
            ComboBox {
                Accessible.name: qsTr("Flag")
                enabled: library.canCull
                model: [qsTr("Rejected"), qsTr("Unflagged"), qsTr("Picked")]
                currentIndex: (library.currentCulling.flag ?? 0) + 1
                onActivated: function(index) {
                    library.setCulling(library.currentCulling.rating, index - 1, library.currentCulling.label)
                    library.focusGrid()
                }
            }
            ComboBox {
                id: colorLabelPicker
                Accessible.name: qsTr("Color label")
                enabled: library.canCull
                model: [qsTr("No label"), qsTr("Red"), qsTr("Yellow"), qsTr("Green"), qsTr("Blue"), qsTr("Purple")]
                currentIndex: library.currentCulling.label ?? 0
                onActivated: function(index) {
                    library.setCulling(library.currentCulling.rating, library.currentCulling.flag, index)
                    library.focusGrid()
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Button {
                text: library.currentMarked ? qsTr("Unmark photo") : qsTr("Mark photo")
                enabled: library.canCull
                onClicked: library.toggleReviewKey()
            }
            Button {
                objectName: "openPhotoCompare"
                text: qsTr("Compare")
                enabled: library.reviewKeys.length === 2 && !library.editor.catalogTransfer
                onClicked: library.openReview("compare")
            }
            Button {
                objectName: "openPhotoSurvey"
                text: qsTr("Survey (%1)").arg(library.reviewKeys.length)
                enabled: library.reviewKeys.length >= 2 && !library.editor.catalogTransfer
                onClicked: library.openReview("survey")
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Button {
                objectName: "pasteToMarked"
                text: qsTr("Paste settings (%1)").arg(library.reviewKeys.length)
                visible: library.editor.hasCopiedSettings
                enabled: library.reviewKeys.length > 0 && !library.editor.catalogTransfer
                onClicked: library.pasteToMarked()
            }
            Button {
                objectName: "presetsToMarked"
                text: qsTr("Apply preset (%1)…").arg(library.reviewKeys.length)
                enabled: library.reviewKeys.length > 0 && !library.editor.catalogTransfer
                onClicked: library.presetsToMarked()
            }
            Button {
                objectName: "copyMarked"
                text: qsTr("Virtual copies (%1)").arg(library.reviewKeys.length)
                // As HistoryPanel's versionsEditable: canEditVersions last.
                enabled: library.reviewKeys.length > 0 && !library.editor.busy && !library.editor.catalogTransfer
                         && !library.editor.batchExportActive && !library.editor.copyImportActive
                         && !library.editor.sidecarWriting
                         && library.editor.canEditVersions
                onClicked: library.copyMarked()
            }
            Button {
                objectName: "undoLibraryPaste"
                text: qsTr("Undo paste")
                visible: library.editor.pastedCount > 0
                enabled: !library.editor.catalogTransfer
                onClicked: library.undoPaste()
            }
        }

        // Photos on disk (issue #232): rename the current photo; remove the marked ones from the
        // catalog, or move them to the trash; undo the last remove or move to the trash.
        RowLayout {
            Layout.fillWidth: true
            Button {
                objectName: "renameLibraryPhoto"
                text: qsTr("Rename…")
                enabled: library.canCull && library.editor.canBackupCatalog
                onClicked: fileDialogs.openRename(library.currentKey,
                                                  fileDialogs.fileName(library.libraryModel.pathAt(grid.currentIndex)))
            }
            Button {
                objectName: "removeMarkedPhotos"
                text: qsTr("Remove from catalog (%1)").arg(library.reviewKeys.length)
                // As copyMarked: canEditVersions last.
                enabled: library.reviewKeys.length > 0 && !library.editor.busy && !library.editor.catalogTransfer
                         && !library.editor.batchExportActive && !library.editor.copyImportActive
                         && !library.editor.sidecarWriting
                         && library.editor.canEditVersions
                onClicked: {
                    library.fileMessage = library.editor.removePhotos(library.reviewKeys)
                    if (library.fileMessage === "")
                        library.reviewKeys = []
                    library.focusGrid()
                }
            }
            Button {
                objectName: "deleteMarkedPhotos"
                text: qsTr("Move to trash (%1)…").arg(library.reviewKeys.length)
                enabled: library.reviewKeys.length > 0 && library.editor.canBackupCatalog
                onClicked: fileDialogs.openDelete(library.reviewKeys)
            }
            Button {
                objectName: "undoFileOperation"
                visible: library.editor.fileUndo.kind !== ""
                text: library.editor.fileUndo.kind === "remove"
                    ? qsTr("Undo remove (%1)").arg(library.editor.fileUndo.count)
                    : qsTr("Undo move to trash (%1)").arg(library.editor.fileUndo.count)
                enabled: !library.editor.catalogTransfer
                onClicked: {
                    library.fileMessage = library.editor.undoFileOperation()
                    library.focusGrid()
                }
            }
        }

        Label {
            objectName: "libraryFileMessage"
            Layout.fillWidth: true
            visible: text.length > 0
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            text: library.fileMessage
        }

        RowLayout {
            Layout.fillWidth: true
            visible: library.stackMode && (library.reviewKeys.length >= 2 || library.currentStack.id !== undefined)
            Button {
                objectName: "createLibraryStack"
                text: qsTr("Stack marked photos")
                visible: library.reviewKeys.length >= 2
                enabled: library.canStackMarked
                onClicked: {
                    const cover = library.editor.createStack(library.reviewKeys)
                    library.reviewKeys = []
                    if (cover)
                        library.focusStackPhoto(cover)
                }
            }
            Button {
                objectName: "toggleLibraryStack"
                visible: library.currentStack.id !== undefined
                text: library.currentStack.expanded
                    ? qsTr("Collapse stack (%1)").arg(library.currentStack.size)
                    : qsTr("Expand stack (%1)").arg(library.currentStack.size)
                enabled: !library.editor.catalogTransfer
                onClicked: {
                    const key = library.currentStack.expanded ? library.currentStack.cover : library.currentKey
                    library.editor.toggleStack(library.currentStack.id)
                    library.focusStackPhoto(key)
                }
            }
            Button {
                objectName: "unstackLibraryPhotos"
                visible: library.currentStack.id !== undefined
                text: qsTr("Unstack photos")
                enabled: !library.editor.catalogTransfer
                onClicked: {
                    library.editor.unstack(library.currentStack.id)
                    library.focusGrid()
                }
            }
        }

        GridView {
            id: grid
            objectName: "libraryGrid"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            cacheBuffer: 0
            cellWidth: width / Math.max(1, Math.floor(width / 145))
            cellHeight: 112
            activeFocusOnTab: true
            keyNavigationEnabled: true
            model: library.libraryModel
            ScrollBar.vertical: ScrollBar {}
            Keys.onPressed: function(event) {
                if (!library.canCull ||
                        (event.modifiers !== Qt.NoModifier && event.modifiers !== Qt.KeypadModifier))
                    return
                const culling = library.currentCulling
                if (event.key === Qt.Key_B)
                    library.editor.toggleQuickCollection(library.currentSourceRow)
                else if (event.key >= Qt.Key_0 && event.key <= Qt.Key_5)
                    library.setCulling(event.key - Qt.Key_0, culling.flag, culling.label)
                else if (event.key === Qt.Key_P || event.key === Qt.Key_X || event.key === Qt.Key_U)
                    library.setCulling(culling.rating, event.key === Qt.Key_P ? 1 : event.key === Qt.Key_X ? -1 : 0, culling.label)
                else
                    return
                event.accepted = true
            }
            Shortcut {
                sequence: "Space"
                autoRepeat: false
                enabled: grid.activeFocus && library.visible && !library.reviewing && library.canCull
                onActivated: library.toggleReviewKey()
            }
            Keys.onReturnPressed: library.openPhoto(library.libraryModel.keyAt(currentIndex))
            Keys.onEnterPressed: library.openPhoto(library.libraryModel.keyAt(currentIndex))

            delegate: Button {
                id: tile
                required property int index
                required property string photoName
                required property string photoKey
                required property int sourceRow
                width: grid.cellWidth - 8
                height: grid.cellHeight - 8
                Accessible.name: photoName
                hoverEnabled: true
                property bool initialized: false
                property string requestedKey: ""
                property int thumbnailRevision: 0
                property int cullingRevision: 0
                readonly property var culling: {
                    const revision = cullingRevision
                    return library.editor.photoCulling(sourceRow)
                }
                readonly property bool inViewport: library.visible && !library.reviewing && visible &&
                    y < grid.contentY + grid.height && y + height > grid.contentY

                function syncThumbnail() {
                    if (!initialized)
                        return
                    const key = inViewport ? photoKey : ""
                    if (key === requestedKey)
                        return
                    if (requestedKey)
                        library.editor.releaseThumbnail(requestedKey)
                    requestedKey = key
                    if (requestedKey)
                        library.editor.requestThumbnail(requestedKey)
                }

                Component.onCompleted: {
                    initialized = true
                    syncThumbnail()
                }
                Component.onDestruction: if (requestedKey && library.editor) library.editor.releaseThumbnail(requestedKey)
                onInViewportChanged: syncThumbnail()
                onPhotoKeyChanged: syncThumbnail()

                Connections {
                    target: library.editor
                    function onPhotoCullingChanged(row) {
                        if (row < 0 || row === tile.sourceRow)
                            ++tile.cullingRevision
                    }
                    function onThumbnailChanged(key) {
                        if (key === tile.requestedKey)
                            ++tile.thumbnailRevision
                    }
                }

                onClicked: {
                    grid.currentIndex = index
                    library.openPhoto(photoKey)
                }

                background: Rectangle {
                    radius: library.cornerRadius
                    color: library.panelColor
                    border.color: grid.currentIndex === tile.index || library.reviewKeys.includes(tile.photoKey)
                        ? library.accentColor : library.borderColor
                    border.width: grid.currentIndex === tile.index ? 2 : 1
                }

                contentItem: ColumnLayout {
                    spacing: 4
                    Image {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        cache: false
                        source: tile.requestedKey
                            ? "image://photos/thumb/" + tile.sourceRow + "/" + tile.thumbnailRevision : ""
                        fillMode: Image.PreserveAspectFit
                    }
                    Label {
                        objectName: "libraryTileCulling"
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        visible: text.length > 0
                        textFormat: Text.PlainText
                        elide: Text.ElideRight
                        text: {
                            const labels = []
                            if (tile.culling.flag !== 0)
                                labels.push(tile.culling.flag > 0 ? qsTr("Picked") : qsTr("Rejected"))
                            if (tile.culling.rating > 0)
                                labels.push("★".repeat(tile.culling.rating))
                            if (tile.culling.label > 0)
                                labels.push(colorLabelPicker.model[tile.culling.label])
                            return labels.join(" · ")
                        }
                    }
                    Label {
                        Layout.fillWidth: true
                        text: tile.photoName
                        textFormat: Text.PlainText
                        elide: Text.ElideMiddle
                    }
                }
            }
        }
    }
}
