pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: library
    required property var editor
    readonly property var libraryModel: editor.libraryModel
    signal photoActivated(int sourceRow)
    // Paste copied settings onto the marked photos, or undo the last paste (issue #15).
    signal pasteToMarked()
    signal presetsToMarked()
    // Apply a metadata preset to the marked photos (issue #235).
    signal metadataPresetsToMarked()
    signal undoPaste()
    // A virtual copy of each marked photo (issue #16).
    signal copyMarked()

    property var reviewKeys: []
    property string reviewMode: ""
    readonly property string currentKey: grid.currentItem?.photoKey ?? ""
    readonly property bool currentMarked: reviewKeys.includes(currentKey)
    readonly property bool reviewing: reviewMode !== ""
    readonly property bool albumDialogOpen: newAlbum.visible || addToAlbum.visible
    // One of the library's own dialogs is open. It has the keyboard, and gives it to the grid as it closes.
    readonly property bool dialogOpen: albumDialogOpen || fileDialogs.dialogOpen

    function toggleReviewKey() {
        if (currentKey === "")
            return
        toggleMark(currentKey)
        focusGrid()
    }
    function toggleMark(key) {
        reviewKeys = reviewKeys.includes(key) ? reviewKeys.filter(entry => entry !== key) : [...reviewKeys, key]
    }
    // The marked photos as the library orders them (issue #291). Those it doesn't show now, such as behind a
    // filter, are marked all the same: they come last, in the order they were imported.
    function markedKeys() {
        const place = key => {
            const row = libraryModel.rowForKey(key)
            return row >= 0 ? row : Number.MAX_SAFE_INTEGER
        }
        return reviewKeys.map(key => ({key: key, row: place(key), source: libraryModel.sourceRowForKey(key)}))
            .filter(photo => photo.source >= 0)
            .sort((left, right) => left.row - right.row || left.source - right.source)
            .map(photo => photo.key)
    }

    // A click marks or unmarks its photo and puts the grid on it (issue #291). It never moves the photos, or
    // the second click of a double-click would land on something else: the rows above the grid keep their
    // height, and a photo partly out of view stays so. The first click of a double-click marks too, so the
    // double-click puts the marks back as they were, and opens the photo that click was on.
    property string clickedKey: ""
    property var marksBeforeClick: []
    Timer {
        id: clickMemory
        interval: 2 * Application.styleHints.mouseDoubleClickInterval
        onTriggered: library.clickedKey = ""
    }
    function clickPhoto(row, key) {
        clickedKey = key
        marksBeforeClick = reviewKeys
        clickMemory.restart()
        grid.highlightWithoutMoving(row)
        if (!editor.catalogTransfer)
            toggleMark(key)
    }
    function doubleClickPhoto(key) {
        const clicked = clickedKey
        clickedKey = ""
        if (clicked !== "")
            reviewKeys = marksBeforeClick
        openPhoto(clicked !== "" ? clicked : key)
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
        text: album.quick ? qsTr("Quick Collection") : album.name,
        quick: album.quick === true
    }))
    readonly property var smartChoices: editor.albums.filter(album => album.smart).map(album => ({
        id: album.id,
        text: album.name,
        detail: album.unsupported ? qsTr("Smart (unsupported)") : qsTr("Smart"),
        rule: album
    }))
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
        // Issue #234's conditions.
        cameraValue = rule?.camera ?? ""
        lensValue = rule?.lens ?? ""
        fileTypeFilter.currentIndex = Math.max(0, fileTypeValues.indexOf((rule?.fileTypes ?? [])[0] ?? ""))
        editedFilter.currentIndex = Math.max(0, [-1, 1, 0].indexOf(rule?.edited ?? -1))
        for (const [field, name] of [[isoMin, "isoMin"], [isoMax, "isoMax"], [focalMin, "focalMin"],
                                     [focalMax, "focalMax"], [apertureMin, "apertureMin"], [apertureMax, "apertureMax"],
                                     [capturedFrom, "capturedFrom"], [capturedTo, "capturedTo"]])
            field.text = String(rule?.[name] ?? "")
        searchDelay.stop()
        displayedSmartRule = Boolean(rule)
    }

    property bool showFilters: false
    // The keyword filter's names: separated by commas, as in the Info section.
    readonly property var filterKeywords: keywordFilter.text.split(/[,\u060c]/).map(name => name.trim())
        .filter(name => name !== "")
    // The metadata conditions (issue #234): the chosen camera and lens ("" for any), and the range fields.
    property string cameraValue: ""
    property string lensValue: ""
    readonly property var fileTypeValues: ["", "jpeg", "png", "tiff", "avif", "raw", "other"]
    readonly property var metadataFields: [isoMin, isoMax, focalMin, focalMax, apertureMin, apertureMax,
                                           capturedFrom, capturedTo]
    // A range field counts once what's typed is a whole value; a half-typed date is no condition yet.
    readonly property bool metadataActive: cameraValue !== "" || lensValue !== "" || fileTypeFilter.currentIndex > 0 ||
        editedFilter.currentIndex > 0 || metadataFields.some(field => field.text.trim() !== "" && field.acceptableInput)
    readonly property bool filtersActive: ratingFilter.currentIndex > 0 ||
        flagFilter.currentIndex > 0 || labelFilter.currentIndex > 0 || filterKeywords.length > 0 || metadataActive
    // Photos can be dragged into the view's own order: Custom order, or a manual album's Library order.
    readonly property bool canReorder: editor.catalogEnabled && !editor.catalogTransfer &&
        !libraryModel.ruleUnsupported && (sortPicker.currentIndex === 5 ||
        (editor.activeAlbum !== "" && !activeSmart && sortPicker.currentIndex === 0))
    property string reorderMessage: ""
    // The tile a dragged photo would land on, or -1.
    property int dropRow: -1

    function metadataConditions() {
        const conditions = {camera: cameraValue, lens: lensValue, edited: [-1, 1, 0][editedFilter.currentIndex]}
        if (fileTypeFilter.currentIndex > 0)
            conditions.fileTypes = [fileTypeValues[fileTypeFilter.currentIndex]]
        for (const [field, name] of [[isoMin, "isoMin"], [isoMax, "isoMax"], [focalMin, "focalMin"],
                                     [focalMax, "focalMax"], [apertureMin, "apertureMin"], [apertureMax, "apertureMax"],
                                     [capturedFrom, "capturedFrom"], [capturedTo, "capturedTo"]]) {
            if (field.text.trim() !== "" && field.acceptableInput)
                conditions[name] = field.text.trim()
        }
        return conditions
    }

    // Drops the photo with key at row of the grid, in the view's custom order.
    function movePhoto(key, row) {
        const error = editor.moveLibraryPhoto(key, row)
        reorderMessage = error === "" ? "" : error === "order"
            ? qsTr("Choose Custom order to arrange photos by dragging.")
            : error === "readOnly" ? qsTr("The order can't be saved right now.") : qsTr("That photo can't be moved there.")
        grid.forceLayout()
        const moved = libraryModel.rowForKey(key)
        if (moved >= 0) {
            grid.currentIndex = moved
            grid.positionViewAtIndex(moved, GridView.Contain)
        }
        focusGrid()
    }

    function applyFilters() {
        searchDelay.stop()
        if (activeSmart)
            return
        const key = currentKey
        libraryModel.setLibraryFilter(searchField.text, ratingFilter.currentIndex,
                                      [2, 1, -1, 0][flagFilter.currentIndex],
                                      labelFilter.currentIndex - 1, sortPicker.currentIndex, filterKeywords,
                                      metadataConditions())
        grid.forceLayout()
        const row = libraryModel.rowForKey(key)
        grid.currentIndex = row >= 0 ? row : grid.count > 0 ? 0 : -1
        if (grid.currentIndex >= 0)
            grid.positionViewAtIndex(grid.currentIndex, GridView.Contain)
    }

    function switchAlbum(id) {
        editor.selectAlbum(id)
        showFromTop()
    }
    // A folder's photos, or every photo's for "", in place of an album's.
    function switchFolder(folder) {
        if (editor.activeAlbum !== "")
            editor.selectAlbum("")
        libraryModel.folder = folder
        showFromTop()
    }
    function showFromTop() {
        focusedKey = ""
        savedOffset = 0
        restorePosition()
    }
    // The grid goes to a photo it shows, such as the one that was open in Develop.
    function follow(key) {
        if (key === "" || key === focusedKey || libraryModel.rowForKey(key) < 0)
            return
        focusedKey = key
        followed = true
    }
    property bool followed: false

    // Why the last remove or undo was refused; empty after one that worked.
    property string fileMessage: ""
    // The controls scroll to a refusal, also one with the same words again, once the next frame has laid it out.
    property bool showsFileMessage: false
    function setFileMessage(message) {
        fileMessage = message
        showsFileMessage = message !== ""
        if (showsFileMessage)
            library.Window.window.update()
    }
    Connections {
        target: library.Window.window
        enabled: library.showsFileMessage
        function onAfterAnimating() {
            library.showsFileMessage = false
            if (fileMessageLabel.visible)
                controls.showRow(fileMessageLabel, fileMessageLabel)
        }
    }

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

    AppDialog {
        id: newAlbum
        objectName: "newAlbumDialog"
        property bool creatingSmart: false
        title: creatingSmart ? qsTr("Save smart collection") : qsTr("New album")
        standardButtons: Dialog.Ok | Dialog.Cancel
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
        ColumnLayout {
            width: parent.width
            AppTextField {
                id: albumName
                objectName: "newAlbumName"
                Layout.fillWidth: true
                Layout.preferredWidth: 250
                placeholderText: newAlbum.creatingSmart ? qsTr("Collection name") : qsTr("Album name")
                onAccepted: if (text.trim().length > 0) newAlbum.accept()
            }
        }
    }

    AppDialog {
        id: addToAlbum
        objectName: "addToAlbumDialog"
        title: qsTr("Add to album")
        standardButtons: Dialog.Ok | Dialog.Cancel
        property string sourceKey: ""
        onAccepted: {
            library.editor.addPhotoToAlbum(albumDestination.currentValue, library.libraryModel.sourceRowForKey(sourceKey))
            library.focusGrid()
        }
        onRejected: library.focusGrid()
        // In a layout with a width of its own: as the dialog's only child, the combo box would set the
        // dialog's implicit width with its own, which can change while the dialog reads it (a binding loop).
        ColumnLayout {
            width: parent.width
            AppComboBox {
                id: albumDestination
                objectName: "albumDestination"
                Layout.fillWidth: true
                Layout.preferredWidth: 250
                model: library.albumChoices
                textRole: "text"
                valueRole: "id"
            }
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
        // A photo the grid doesn't show can't be come back to: the grid stays where it is.
        if (libraryModel.rowForKey(key) >= 0)
            rememberPosition(key)
        else
            rememberPosition()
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
        if (followed && grid.currentIndex >= 0)
            grid.positionViewAtIndex(grid.currentIndex, GridView.Contain)
        followed = false
        // This often runs late (Qt.callLater), after a dialog has opened: typing must stay in it.
        if (!dialogOpen)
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

    // Buttons and lists side by side, and on another line where they don't fit.
    component Bar: Flow {
        Layout.fillWidth: true
        spacing: 5
    }

    // A button whose text a click on a photo can change. It is always wide enough for each of its texts, so
    // the click never moves a button to another line, which would move the photos (issue #291).
    component SteadyButton: ActionButton {
        id: steady
        required property list<string> texts
        FontMetrics {
            id: metrics
            font: steady.font
        }
        width: Math.max(implicitWidth, leftPadding + rightPadding
                        + Math.ceil(Math.max(...texts.map(text => metrics.advanceWidth(text)))))
    }
    // One that counts the marked photos.
    component CountButton: SteadyButton {
        required property var label // The text for a count.
        text: label(library.reviewKeys.length)
        texts: library.widestCounts.map(label)
    }
    // Every photo of the catalog can be marked, or be in one stack: numbers as wide as any up to that.
    property int photoTotal: 0
    readonly property var widestCounts: [..."0123456789"].map(digit => digit.repeat(String(photoTotal).length))
    function countPhotos() { photoTotal = editor.photoModel.rowCount() }
    Component.onCompleted: countPhotos()
    Connections {
        target: library.editor.photoModel
        function onRowsInserted() { library.countPhotos() }
        function onModelReset() { library.countPhotos() }
    }

    RowLayout {
        anchors.fill: parent
        visible: !library.reviewing
        spacing: 0

        SidePanel {
            id: side
            onLeft: true
            shown: workspace.libraryLeftOpen
            // The photos keep the most of a narrow window.
            panelWidth: Math.min(workspace.libraryLeftWidth, Math.max(workspace.leftMinimum, library.width - 440))
            panelName: qsTr("left panel")
            railName: "showLibraryPanel"
            gripName: "libraryPanelGrip"
            hideButton: panel.hideButton
            onToggled: workspace.libraryLeftOpen = !workspace.libraryLeftOpen
            onResized: width => workspace.libraryLeftWidth = width

            LibraryPanel {
                id: panel
                objectName: "libraryPanel"
                anchors.fill: parent
                editor: library.editor
                albums: library.albumChoices.filter(album => !album.quick)
                collections: library.albumChoices.filter(album => album.quick).concat(library.smartChoices)
                canCull: library.canCull
                canAddPhoto: library.canCull && library.albumChoices.length > 0
                onHide: side.toggle()
                onFolderChosen: folder => library.switchFolder(folder)
                onAlbumChosen: id => library.switchAlbum(id)
                onNewAlbum: {
                    newAlbum.creatingSmart = false
                    newAlbum.open()
                }
                onAddToAlbum: {
                    addToAlbum.sourceKey = library.currentKey
                    addToAlbum.open()
                }
                onRemoveFromAlbum: {
                    library.editor.removePhotoFromAlbum(library.editor.activeAlbum, library.currentSourceRow)
                    library.focusGrid()
                }
                onNewFolder: fileDialogs.openNewFolder(library.libraryModel.folder)
                onRenameFolder: fileDialogs.openRenameFolder(library.libraryModel.folder)
                onMoveFolder: fileDialogs.openMoveFolder(library.libraryModel.folder)
            }
        }

        ColumnLayout {
            id: rows
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumWidth: 0
            // Two lines in place of one for the filters that share a row's width.
            readonly property bool narrow: width < 640

            // In a short window these scroll, so the photos below keep at least a row.
            PanelScroll {
                id: controls
                objectName: "libraryControls"
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(controlRows.implicitHeight, Math.max(120, rows.height - 150))
                gutter: controlRows.implicitHeight > height + 1 ? theme.spacing.l : 0

                ColumnLayout {
                    id: controlRows
                    width: controls.innerWidth

                    RowLayout {
                        Layout.fillWidth: true
                        AppTextField {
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
                        AppComboBox {
                            id: sortPicker
                            objectName: "librarySort"
                            enabled: !library.activeSmart
                            Accessible.name: qsTr("Sort photos")
                            // Capture time and Custom order are issue #234's; their indexes are LibraryFilter::Order's.
                            model: [qsTr("Library order"), qsTr("Newest imported"), qsTr("Filename"), qsTr("Highest rating"),
                                    qsTr("Capture time"), qsTr("Custom order")]
                            onActivated: { library.applyFilters(); library.focusGrid() }
                        }
                        ActionButton {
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

                    Bar {
                        visible: library.showFilters
                        AppComboBox {
                            id: ratingFilter
                            objectName: "libraryRatingFilter"
                            enabled: !library.activeSmart
                            Accessible.name: qsTr("Minimum rating")
                            model: [qsTr("Any rating"), "★", "★★", "★★★", "★★★★", "★★★★★"]
                            onActivated: { library.applyFilters(); library.focusGrid() }
                        }
                        AppComboBox {
                            id: flagFilter
                            objectName: "libraryFlagFilter"
                            enabled: !library.activeSmart
                            Accessible.name: qsTr("Filter by flag")
                            model: [qsTr("Any flag"), qsTr("Picked"), qsTr("Rejected"), qsTr("Unflagged")]
                            onActivated: { library.applyFilters(); library.focusGrid() }
                        }
                        AppComboBox {
                            id: labelFilter
                            objectName: "libraryLabelFilter"
                            enabled: !library.activeSmart
                            Accessible.name: qsTr("Filter by color label")
                            model: [qsTr("Any label")].concat(colorLabelPicker.model)
                            onActivated: { library.applyFilters(); library.focusGrid() }
                        }
                        // Photos must carry every keyword listed, whatever its case or Unicode form.
                        AppTextField {
                            id: keywordFilter
                            objectName: "libraryKeywordFilter"
                            width: 190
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
                        ActionButton {
                            text: qsTr("Clear filters")
                            enabled: !library.activeSmart && (library.filtersActive || searchField.text.length > 0)
                            onClicked: {
                                searchField.clear()
                                keywordFilter.clear()
                                ratingFilter.currentIndex = 0
                                flagFilter.currentIndex = 0
                                labelFilter.currentIndex = 0
                                library.cameraValue = ""
                                library.lensValue = ""
                                fileTypeFilter.currentIndex = 0
                                editedFilter.currentIndex = 0
                                for (const field of library.metadataFields)
                                    field.clear()
                                library.applyFilters()
                                library.focusGrid()
                            }
                        }
                        ActionButton {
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

                    // Source metadata, file type, and edits (issue #234). Photos whose metadata hasn't been read yet
                    // aren't shown by a metadata condition; the line below counts them while they are read.
                    GridLayout {
                        visible: library.showFilters
                        Layout.fillWidth: true
                        columns: rows.narrow ? 2 : 4
                        AppComboBox {
                            id: cameraFilter
                            objectName: "libraryCameraFilter"
                            Layout.fillWidth: true
                            Layout.minimumWidth: 100
                            enabled: !library.activeSmart
                            Accessible.name: qsTr("Filter by camera")
                            // A chosen camera stays listed while no photo with it is read yet.
                            readonly property var values: [""].concat(library.libraryModel.cameras,
                                library.cameraValue !== "" && !library.libraryModel.cameras.includes(library.cameraValue)
                                ? [library.cameraValue] : [])
                            model: values.map(value => value === "" ? qsTr("Any camera") : value)
                            currentIndex: Math.max(0, values.indexOf(library.cameraValue))
                            onActivated: function(index) {
                                library.cameraValue = values[index]
                                library.applyFilters()
                                library.focusGrid()
                            }
                        }
                        AppComboBox {
                            id: lensFilter
                            objectName: "libraryLensFilter"
                            Layout.fillWidth: true
                            Layout.minimumWidth: 100
                            enabled: !library.activeSmart
                            Accessible.name: qsTr("Filter by lens")
                            readonly property var values: [""].concat(library.libraryModel.lenses,
                                library.lensValue !== "" && !library.libraryModel.lenses.includes(library.lensValue)
                                ? [library.lensValue] : [])
                            model: values.map(value => value === "" ? qsTr("Any lens") : value)
                            currentIndex: Math.max(0, values.indexOf(library.lensValue))
                            onActivated: function(index) {
                                library.lensValue = values[index]
                                library.applyFilters()
                                library.focusGrid()
                            }
                        }
                        AppComboBox {
                            id: fileTypeFilter
                            Layout.fillWidth: rows.narrow
                            objectName: "libraryFileTypeFilter"
                            enabled: !library.activeSmart
                            Accessible.name: qsTr("Filter by file type")
                            model: [qsTr("Any file type"), "JPEG", "PNG", "TIFF", "AVIF", qsTr("RAW"), qsTr("Other")]
                            onActivated: { library.applyFilters(); library.focusGrid() }
                        }
                        AppComboBox {
                            id: editedFilter
                            Layout.fillWidth: rows.narrow
                            objectName: "libraryEditedFilter"
                            enabled: !library.activeSmart
                            Accessible.name: qsTr("Filter by edits")
                            model: [qsTr("Edited or not"), qsTr("Edited"), qsTr("Unedited")]
                            onActivated: { library.applyFilters(); library.focusGrid() }
                        }
                    }

                    // Ranges: each end may be left blank. Dates are the capture date as the camera's clock said it.
                    GridLayout {
                        visible: library.showFilters
                        Layout.fillWidth: true
                        columns: rows.narrow ? 4 : 8
                        AppTextField {
                            id: isoMin
                            objectName: "libraryIsoMin"
                            Layout.fillWidth: true
                            Layout.minimumWidth: 48
                            enabled: !library.activeSmart
                            placeholderText: qsTr("ISO from")
                            Accessible.name: qsTr("ISO from")
                            validator: IntValidator { bottom: 1 }
                            onTextChanged: searchDelay.restart()
                            onAccepted: { library.applyFilters(); library.focusGrid() }
                            Keys.onEscapePressed: library.focusGrid()
                        }
                        AppTextField {
                            id: isoMax
                            objectName: "libraryIsoMax"
                            Layout.fillWidth: true
                            Layout.minimumWidth: 48
                            enabled: !library.activeSmart
                            placeholderText: qsTr("ISO to")
                            Accessible.name: qsTr("ISO to")
                            validator: IntValidator { bottom: 1 }
                            onTextChanged: searchDelay.restart()
                            onAccepted: { library.applyFilters(); library.focusGrid() }
                            Keys.onEscapePressed: library.focusGrid()
                        }
                        AppTextField {
                            id: focalMin
                            objectName: "libraryFocalMin"
                            Layout.fillWidth: true
                            Layout.minimumWidth: 48
                            enabled: !library.activeSmart
                            placeholderText: qsTr("mm from")
                            Accessible.name: qsTr("Focal length from, in millimeters")
                            validator: DoubleValidator { bottom: 0; notation: DoubleValidator.StandardNotation; locale: "C" }
                            onTextChanged: searchDelay.restart()
                            onAccepted: { library.applyFilters(); library.focusGrid() }
                            Keys.onEscapePressed: library.focusGrid()
                        }
                        AppTextField {
                            id: focalMax
                            objectName: "libraryFocalMax"
                            Layout.fillWidth: true
                            Layout.minimumWidth: 48
                            enabled: !library.activeSmart
                            placeholderText: qsTr("mm to")
                            Accessible.name: qsTr("Focal length to, in millimeters")
                            validator: DoubleValidator { bottom: 0; notation: DoubleValidator.StandardNotation; locale: "C" }
                            onTextChanged: searchDelay.restart()
                            onAccepted: { library.applyFilters(); library.focusGrid() }
                            Keys.onEscapePressed: library.focusGrid()
                        }
                        AppTextField {
                            id: apertureMin
                            objectName: "libraryApertureMin"
                            Layout.fillWidth: true
                            Layout.minimumWidth: 48
                            enabled: !library.activeSmart
                            placeholderText: qsTr("f/ from")
                            Accessible.name: qsTr("Aperture from, as an f-number")
                            validator: DoubleValidator { bottom: 0; notation: DoubleValidator.StandardNotation; locale: "C" }
                            onTextChanged: searchDelay.restart()
                            onAccepted: { library.applyFilters(); library.focusGrid() }
                            Keys.onEscapePressed: library.focusGrid()
                        }
                        AppTextField {
                            id: apertureMax
                            objectName: "libraryApertureMax"
                            Layout.fillWidth: true
                            Layout.minimumWidth: 48
                            enabled: !library.activeSmart
                            placeholderText: qsTr("f/ to")
                            Accessible.name: qsTr("Aperture to, as an f-number")
                            validator: DoubleValidator { bottom: 0; notation: DoubleValidator.StandardNotation; locale: "C" }
                            onTextChanged: searchDelay.restart()
                            onAccepted: { library.applyFilters(); library.focusGrid() }
                            Keys.onEscapePressed: library.focusGrid()
                        }
                        AppTextField {
                            id: capturedFrom
                            objectName: "libraryCapturedFrom"
                            Layout.fillWidth: true
                            Layout.minimumWidth: 90
                            enabled: !library.activeSmart
                            placeholderText: qsTr("Taken from")
                            Accessible.name: qsTr("Taken from")
                            Accessible.description: qsTr("A date as YYYY-MM-DD.")
                            validator: RegularExpressionValidator { regularExpression: /\d{4}-\d{2}-\d{2}/ }
                            onTextChanged: searchDelay.restart()
                            onAccepted: { library.applyFilters(); library.focusGrid() }
                            Keys.onEscapePressed: library.focusGrid()
                        }
                        AppTextField {
                            id: capturedTo
                            objectName: "libraryCapturedTo"
                            Layout.fillWidth: true
                            Layout.minimumWidth: 90
                            enabled: !library.activeSmart
                            placeholderText: qsTr("Taken to")
                            Accessible.name: qsTr("Taken to")
                            Accessible.description: qsTr("A date as YYYY-MM-DD.")
                            validator: RegularExpressionValidator { regularExpression: /\d{4}-\d{2}-\d{2}/ }
                            onTextChanged: searchDelay.restart()
                            onAccepted: { library.applyFilters(); library.focusGrid() }
                            Keys.onEscapePressed: library.focusGrid()
                        }
                    }

                    Label {
                        objectName: "libraryUnreadMetadata"
                        Layout.fillWidth: true
                        visible: library.libraryModel.unreadCount > 0
                        wrapMode: Text.Wrap
                        textFormat: Text.PlainText
                        text: sortPicker.currentIndex === 4 && !library.metadataActive
                            ? qsTr("%n photo(s) placed last until their metadata is read. Reading it in the background…", "",
                                   library.libraryModel.unreadCount)
                            : qsTr("%n photo(s) not shown until their metadata is read. Reading it in the background…", "",
                                   library.libraryModel.unreadCount)
                    }

                    Label {
                        objectName: "libraryUnsupportedRule"
                        Layout.fillWidth: true
                        visible: library.libraryModel.ruleUnsupported
                        wrapMode: Text.Wrap
                        textFormat: Text.PlainText
                        text: qsTr("This smart collection was saved by a newer Photo Lab, so it shows no photos here. " +
                                   "Its rule is kept unchanged.")
                    }

                    Label {
                        objectName: "libraryReorderMessage"
                        Layout.fillWidth: true
                        visible: text.length > 0
                        wrapMode: Text.Wrap
                        textFormat: Text.PlainText
                        text: library.reorderMessage
                    }

                    Bar {
                        AppComboBox {
                            Accessible.name: qsTr("Rating")
                            implicitContentWidthPolicy: ComboBox.WidestText
                            enabled: library.canCull
                            model: [qsTr("Unrated"), "★", "★★", "★★★", "★★★★", "★★★★★"]
                            currentIndex: library.currentCulling.rating ?? 0
                            onActivated: function(index) {
                                library.setCulling(index, library.currentCulling.flag, library.currentCulling.label)
                                library.focusGrid()
                            }
                        }
                        AppComboBox {
                            Accessible.name: qsTr("Flag")
                            implicitContentWidthPolicy: ComboBox.WidestText
                            enabled: library.canCull
                            model: [qsTr("Rejected"), qsTr("Unflagged"), qsTr("Picked")]
                            currentIndex: (library.currentCulling.flag ?? 0) + 1
                            onActivated: function(index) {
                                library.setCulling(library.currentCulling.rating, index - 1, library.currentCulling.label)
                                library.focusGrid()
                            }
                        }
                        AppComboBox {
                            id: colorLabelPicker
                            Accessible.name: qsTr("Color label")
                            implicitContentWidthPolicy: ComboBox.WidestText
                            enabled: library.canCull
                            model: [qsTr("No label"), qsTr("Red"), qsTr("Yellow"), qsTr("Green"), qsTr("Blue"), qsTr("Purple")]
                            currentIndex: library.currentCulling.label ?? 0
                            onActivated: function(index) {
                                library.setCulling(library.currentCulling.rating, library.currentCulling.flag, index)
                                library.focusGrid()
                            }
                        }
                        SteadyButton {
                            objectName: "markLibraryPhoto"
                            text: library.currentMarked ? qsTr("Unmark photo") : qsTr("Mark photo")
                            texts: [qsTr("Unmark photo"), qsTr("Mark photo")]
                            enabled: library.canCull
                            onClicked: library.toggleReviewKey()
                        }
                        ActionButton {
                            objectName: "openPhotoCompare"
                            text: qsTr("Compare")
                            enabled: library.reviewKeys.length === 2 && !library.editor.catalogTransfer
                            onClicked: library.openReview("compare")
                        }
                        CountButton {
                            objectName: "openPhotoSurvey"
                            label: count => qsTr("Survey (%1)").arg(count)
                            enabled: library.reviewKeys.length >= 2 && !library.editor.catalogTransfer
                            onClicked: library.openReview("survey")
                        }
                    }

                    Bar {
                        CountButton {
                            objectName: "pasteToMarked"
                            label: count => qsTr("Paste settings (%1)").arg(count)
                            visible: library.editor.hasCopiedSettings
                            enabled: library.reviewKeys.length > 0 && !library.editor.catalogTransfer
                            onClicked: library.pasteToMarked()
                        }
                        CountButton {
                            objectName: "presetsToMarked"
                            label: count => qsTr("Apply preset (%1)…").arg(count)
                            enabled: library.reviewKeys.length > 0 && !library.editor.catalogTransfer
                            onClicked: library.presetsToMarked()
                        }
                        CountButton {
                            objectName: "metadataPresetsToMarked"
                            label: count => qsTr("Metadata preset (%1)…").arg(count)
                            enabled: library.reviewKeys.length > 0 && !library.editor.catalogTransfer
                            onClicked: library.metadataPresetsToMarked()
                        }
                        CountButton {
                            objectName: "copyMarked"
                            label: count => qsTr("Virtual copies (%1)").arg(count)
                            // As HistoryPanel's versionsEditable: canEditVersions last.
                            enabled: library.reviewKeys.length > 0 && !library.editor.busy && !library.editor.catalogTransfer
                                     && !library.editor.batchExportActive && !library.editor.copyImportActive
                                     && !library.editor.sidecarWriting
                                     && library.editor.canEditVersions
                            onClicked: library.copyMarked()
                        }
                        ActionButton {
                            objectName: "undoLibraryPaste"
                            text: qsTr("Undo paste")
                            visible: library.editor.pastedCount > 0
                            enabled: !library.editor.catalogTransfer
                            onClicked: library.undoPaste()
                        }
                        // Photos on disk (issue #232): rename the current photo; remove the marked ones from the
                        // catalog, or move them to the trash; undo the last remove or move to the trash.
                        ActionButton {
                            objectName: "renameLibraryPhoto"
                            text: qsTr("Rename…")
                            enabled: library.canCull && library.editor.canBackupCatalog
                            onClicked: fileDialogs.openRename(library.currentKey,
                                                              fileDialogs.fileName(library.libraryModel.pathAt(grid.currentIndex)))
                        }
                        CountButton {
                            objectName: "removeMarkedPhotos"
                            label: count => qsTr("Remove from catalog (%1)").arg(count)
                            // As copyMarked: canEditVersions last.
                            enabled: library.reviewKeys.length > 0 && !library.editor.busy && !library.editor.catalogTransfer
                                     && !library.editor.batchExportActive && !library.editor.copyImportActive
                                     && !library.editor.sidecarWriting
                                     && library.editor.canEditVersions
                            onClicked: {
                                library.setFileMessage(library.editor.removePhotos(library.reviewKeys))
                                if (library.fileMessage === "")
                                    library.reviewKeys = []
                                library.focusGrid()
                            }
                        }
                        CountButton {
                            objectName: "deleteMarkedPhotos"
                            label: count => qsTr("Move to trash (%1)…").arg(count)
                            enabled: library.reviewKeys.length > 0 && library.editor.canBackupCatalog
                            onClicked: fileDialogs.openDelete(library.reviewKeys)
                        }
                        ActionButton {
                            objectName: "undoFileOperation"
                            visible: library.editor.fileUndo.kind !== ""
                            text: library.editor.fileUndo.kind === "remove"
                                ? qsTr("Undo remove (%1)").arg(library.editor.fileUndo.count)
                                : qsTr("Undo move to trash (%1)").arg(library.editor.fileUndo.count)
                            enabled: !library.editor.catalogTransfer
                            onClicked: {
                                library.setFileMessage(library.editor.undoFileOperation())
                                library.focusGrid()
                            }
                        }
                    }

                    Label {
                        id: fileMessageLabel
                        objectName: "libraryFileMessage"
                        Layout.fillWidth: true
                        visible: text.length > 0
                        wrapMode: Text.Wrap
                        textFormat: Text.PlainText
                        text: library.fileMessage
                    }

                    // Shown, enabled or not, wherever photos can be stacked: coming and going with the marks or
                    // the highlighted photo, it would move the photos under a double-click (issue #291).
                    Bar {
                        objectName: "libraryStackActions"
                        visible: library.stackMode
                        ActionButton {
                            objectName: "createLibraryStack"
                            text: qsTr("Stack marked photos")
                            enabled: library.canStackMarked
                            onClicked: {
                                const cover = library.editor.createStack(library.reviewKeys)
                                library.reviewKeys = []
                                if (cover)
                                    library.focusStackPhoto(cover)
                            }
                        }
                        SteadyButton {
                            objectName: "toggleLibraryStack"
                            text: library.currentStack.id === undefined ? qsTr("Expand stack")
                                : library.currentStack.expanded
                                ? qsTr("Collapse stack (%1)").arg(library.currentStack.size)
                                : qsTr("Expand stack (%1)").arg(library.currentStack.size)
                            texts: library.widestCounts.map(count => qsTr("Collapse stack (%1)").arg(count))
                                .concat(library.widestCounts.map(count => qsTr("Expand stack (%1)").arg(count)))
                            enabled: library.currentStack.id !== undefined && !library.editor.catalogTransfer
                            onClicked: {
                                const key = library.currentStack.expanded ? library.currentStack.cover : library.currentKey
                                library.editor.toggleStack(library.currentStack.id)
                                library.focusStackPhoto(key)
                            }
                        }
                        ActionButton {
                            objectName: "unstackLibraryPhotos"
                            text: qsTr("Unstack photos")
                            enabled: library.currentStack.id !== undefined && !library.editor.catalogTransfer
                            onClicked: {
                                library.editor.unstack(library.currentStack.id)
                                library.focusGrid()
                            }
                        }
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
                // While set, a new current photo doesn't bring itself into view.
                property bool still: false
                highlightMoveDuration: still ? 0 : theme.motion.reveal
                function highlightWithoutMoving(row) {
                    const place = contentY
                    still = true
                    currentIndex = row
                    contentY = place
                    still = false
                }
                model: library.libraryModel
                ScrollBar.vertical: AppScrollBar {}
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
                // The check on a marked photo (issue #291). Only a marked tile makes one (issue #244), and it only
                // shows the mark: the mouse goes through it to the tile. Its edge is the tick's color, which
                // contrasts with the accent, so one of the two shows on any photo.
                Component {
                    id: markBadge
                    Rectangle {
                        objectName: "libraryTileMark"
                        implicitWidth: 18
                        implicitHeight: 18
                        radius: height / 2
                        color: theme.accent
                        border.color: theme.text.onAccent
                        AppIcon {
                            anchors.centerIn: parent
                            size: 14
                            name: "check"
                            color: theme.text.onAccent
                        }
                    }
                }
                Keys.onReturnPressed: library.openPhoto(library.libraryModel.keyAt(currentIndex))
                Keys.onEnterPressed: library.openPhoto(library.libraryModel.keyAt(currentIndex))

                delegate: Button {
                    id: tile
                    required property int index
                    required property string photoName
                    required property string photoKey
                    required property int sourceRow
                    // Counts this photo's thumbnail changes (a model role, so a new thumbnail reloads its
                    // own tile only, issue #244).
                    required property int thumbnailRevision
                    // The photo's culling, from the model's roles: a change updates its own tile, and a tile
                    // made while the grid fills asks nothing of the editor (issue #244).
                    required property int rating
                    required property int flag
                    required property int colorLabel
                    width: grid.cellWidth - 8
                    height: grid.cellHeight - 8
                    readonly property bool marked: library.reviewKeys.includes(photoKey)
                    Accessible.name: marked ? qsTr("%1, marked").arg(photoName) : photoName
                    hoverEnabled: true
                    // The grid is one stop, whose arrows move between the tiles; it has the focus and the ring.
                    focusPolicy: Qt.NoFocus
                    onPressed: grid.forceActiveFocus(Qt.MouseFocusReason)
                    property bool initialized: false
                    property string requestedKey: ""
                    readonly property var culling: ({rating: rating, flag: flag, label: colorLabel})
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


                    onClicked: library.clickPhoto(index, photoKey)
                    onDoubleClicked: library.doubleClickPhoto(photoKey)

                    // Dragging a photo onto another's place puts it there, in the view's custom order (issue
                    // #234). A drag takes the press from the button, so it never marks or opens the photo. The
                    // handler exists only while the order can be changed: the tiles made as the grid fills, or a
                    // filter or sort shows other photos, don't pay for it (issue #244). It belongs to the button
                    // itself: on an item over the button, it kept plain clicks from the button (issue #291).
                    Instantiator {
                        active: library.canReorder
                        // A backup can end reordering mid-drag; the handler then goes without
                        // reporting the drop, so clear the drop highlight here.
                        onActiveChanged: if (!active) library.dropRow = -1
                        delegate: DragHandler {
                            objectName: "libraryReorderDrag"
                            parent: tile
                            target: null
                            property point contentPoint
                            onCentroidChanged: {
                                if (!active)
                                    return
                                contentPoint = tile.mapToItem(grid.contentItem, centroid.position.x,
                                                              centroid.position.y)
                                library.dropRow = grid.indexAt(contentPoint.x, contentPoint.y)
                            }
                            onActiveChanged: {
                                if (active)
                                    return
                                const row = grid.indexAt(contentPoint.x, contentPoint.y)
                                library.dropRow = -1
                                if (row >= 0 && row !== tile.index)
                                    library.movePhoto(tile.photoKey, row)
                            }
                        }
                    }

                    background: TileFrame {
                        hovered: tile.hovered
                        pressed: tile.pressed
                        chosen: grid.currentIndex === tile.index || library.dropRow === tile.index
                        marked: tile.marked
                        ringed: grid.activeFocus && theme.focusVisible && grid.currentIndex === tile.index
                    }

                    contentItem: ColumnLayout {
                        spacing: 4
                        Image {
                            id: thumbnail
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            cache: false
                            source: tile.requestedKey
                                ? "image://photos/thumb/" + tile.sourceRow + "/" + tile.thumbnailRevision : ""
                            fillMode: Image.PreserveAspectFit
                            // In the picture's own corner, whatever its shape, and never over the text below. It
                            // is no part of the layout, so nothing moves as it comes and goes.
                            Loader {
                                x: thumbnail.status === Image.Ready
                                    ? Math.round((thumbnail.width - thumbnail.paintedWidth) / 2) : 0
                                y: thumbnail.status === Image.Ready
                                    ? Math.max(0, Math.min(thumbnail.height - height,
                                                           Math.round((thumbnail.height - thumbnail.paintedHeight) / 2))) : 0
                                active: tile.marked
                                sourceComponent: markBadge
                            }
                        }
                        Label {
                            objectName: "libraryTileCulling"
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            visible: text.length > 0
                            textFormat: Text.PlainText
                            elide: Text.ElideRight
                            color: tile.enabled ? theme.text.primary : theme.text.disabled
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
                            color: tile.enabled ? theme.text.primary : theme.text.disabled
                            textFormat: Text.PlainText
                            elide: Text.ElideMiddle
                        }
                    }
                }
            }
        }
    }

    function togglePanel() { side.toggle() }
}
