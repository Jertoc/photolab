import QtQuick
import QtQuick.Controls
import QtQuick.Window
import QtQuick.Layouts

ApplicationWindow {
    id: win
    width: 1160
    height: 760
    minimumWidth: 680
    minimumHeight: 540
    visible: true
    title: "Photo Lab"
    color: theme.surface.window
    font.pixelSize: theme.fontSize.body
    // The design tokens for what the app doesn't style itself: plain labels, scroll bars (mid, and dark
    // while dragged), and busy indicators (dark).
    palette {
        window: theme.surface.window
        windowText: theme.text.primary
        base: theme.surface.sunken
        alternateBase: theme.surface.card
        text: theme.text.primary
        placeholderText: theme.text.secondary
        button: theme.surface.raised
        buttonText: theme.text.primary
        brightText: theme.text.primary
        light: theme.surface.hover
        midlight: theme.surface.pressed
        mid: theme.border.control
        dark: theme.text.secondary
        shadow: theme.surface.sunken
        highlight: theme.accent
        highlightedText: theme.text.onAccent
        link: theme.accent
        toolTipBase: theme.surface.menu
        toolTipText: theme.text.primary
        disabled {
            windowText: theme.text.disabled
            text: theme.text.disabled
            buttonText: theme.text.disabled
        }
    }

    Connections {
        target: workspace
        function onNotSaved() {
            win.pasteMessage = qsTr("The layout couldn't be saved, so it lasts only until Photo Lab closes.")
        }
    }
    Connections {
        target: theme
        function onFollowOmarchyThemeNotSaved() {
            win.pasteMessage = qsTr("The theme setting couldn't be saved, so it lasts only until Photo Lab closes.")
        }
        function onReduceMotionNotSaved() {
            win.pasteMessage = qsTr("Reduce motion couldn't be saved, so it lasts only until Photo Lab closes.")
        }
    }

    readonly property bool hasSelection: backend.selected >= 0
    readonly property bool hasPhoto: backend.sourceReady
    readonly property bool canEdit: !win.showLibrary && win.hasPhoto && !backend.catalogTransfer && !restoreDialog.opened
    readonly property bool canImport: !backend.busy && !backend.catalogLoadError && !win.cropping && !restoreDialog.opened && !importDialog.opened && !library.albumDialogOpen
    readonly property bool canSwitchView: !win.cropping && !backend.catalogTransfer && !backend.catalogLoadError && !restoreDialog.opened && !importDialog.opened && !library.albumDialogOpen
    readonly property bool compact: height < 660
    property bool showLibrary: false
    property bool openedFromLibrary: false
    // The filmstrip shows only marked photos while one of them is open: an import, a new virtual copy, or
    // another catalog opens one that isn't, and shows all photos again.
    readonly property string openKey: backend.photoKey
    onOpenKeyChanged: if (backend.markedModel.keys.length > 0 && !backend.markedModel.keys.includes(openKey))
        backend.markedModel.keys = []
    property bool actualPixels: false
    readonly property bool wantsDetail: win.canEdit && !win.cropping && win.actualPixels
    onWantsDetailChanged: backend.setDetailZoom(wantsDetail, original)
    onOriginalChanged: {
        backend.setDetailZoom(wantsDetail, original)
        if (original)
            endPicking()
    }
    property bool original: false
    // Picking a neutral point for white balance (issue #13), and whether the last pick was too dark.
    property bool pickingNeutral: false
    property bool neutralTooDark: false
    // Picking a color for a sampled range (issue #14), in the Color section, with the same picker, and why
    // the last pick added nothing: 0 none, 1 too gray, 2 already four.
    property bool pickingColor: false
    property int colorRefused: 0
    // Picking the depth lens blur keeps sharp (issue #25), in the Effects section.
    property bool pickingFocus: false
    // The focus is picked on the map: without one (Remove, undo), picking ends, as its button goes.
    readonly property bool lensBlurPresent: !!backend.lensBlur.present
    onLensBlurPresentChanged: if (!lensBlurPresent) pickingFocus = false
    readonly property bool picking: pickingNeutral || pickingColor || pickingFocus
    function endPicking() {
        pickingNeutral = false
        pickingColor = false
        pickingFocus = false
    }
    // Picking is for the edited photo as shown, fitted: the original, 1:1, the library, or losing the
    // photo ends it.
    onCanEditChanged: if (!canEdit) endPicking()
    onActualPixelsChanged: if (actualPixels) endPicking()
    // The values when a pick was refused as too dark: the message stays until they change.
    property var neutralTooDarkValues: null
    onNeutralTooDarkChanged: neutralTooDarkValues = neutralTooDark ? win.editState() : null
    property var colorRefusedValues: null
    onColorRefusedChanged: colorRefusedValues = colorRefused ? win.editState() : null
    function editState() { return JSON.stringify([backend.values, backend.curves, backend.sampledColors]) }
    property bool cropping: false
    // The clipping overlay on the fitted photo (issue #20); preview only.
    property bool showClipping: false
    // The chosen mask's red overlay (issue #22), toggled with O.
    property bool showMaskOverlay: false
    // Visualize spots (issue #24, slice 2): display only, kept across photos for the session.
    property bool visualizeSpots: false
    // Visualize depth (issue #25), in the Effects section: display only, kept across photos for the session.
    property bool visualizeDepth: false
    property int statusCode: 0
    property int skippedDuplicates: 0
    property int unreadableSidecars: 0
    property int differingSidecars: 0
    property int copiedPhotos: -1
    property int failedCopies: 0
    property bool copyCancelled: false
    property bool quitWhenCopyFinishes: false
    property bool quitWhenExportFinishes: false
    // The last export of shown photos: written, skipped, and failed, or written -1 for none.
    property var batchResult: ({ written: -1, skipped: 0, failed: 0, cancelled: false })
    property bool batchExportWasActive: false
    property string pickerError: ""
    property string pasteMessage: ""
    // Copy and paste settings (issue #15): copy from the open photo; paste onto it, or in the library
    // onto the marked photos.
    function copySettings() {
        if (backend.copySettings())
            win.pasteMessage = qsTr("Settings copied.")
    }
    function pasteSettings() {
        if (!backend.hasCopiedSettings)
            return
        if (!win.showLibrary)
            pasteDialog.openFor([])
        else if (library.reviewKeys.length > 0)
            pasteDialog.openFor(library.reviewKeys)
        else
            win.pasteMessage = qsTr("Mark the photos to paste settings onto.")
    }
    function showPresets() {
        if (!win.showLibrary)
            presetsDialog.openFor([])
        else if (library.reviewKeys.length > 0)
            presetsDialog.openFor(library.reviewKeys)
    }
    function presetApplied(changed) {
        pasteMessage = changed > 0 ? qsTr("Preset applied to photos (%1).").arg(changed)
                                   : qsTr("Nothing to change: the photos already have these settings.")
    }
    function undoPaste() {
        const result = backend.undoPaste()
        // Nothing reverted or skipped: refused, as during a catalog transfer, which shows its own status.
        if (result.reverted === 0 && result.skipped === 0)
            return
        win.pasteMessage = [result.reverted > 0 ? qsTr("Paste undone (%1).").arg(result.reverted) : "",
                            result.skipped > 0 ? qsTr("Kept photos edited since the paste (%1).").arg(result.skipped) : ""]
            .filter(message => message.length > 0).join(" ")
    }
    property bool discardConfirmed: false
    property bool quitWhenSaved: false
    // A scheduled catalog backup due on quitting runs first (issue #243); once it has run, or failed, the
    // next close goes ahead.
    property bool quitWhenBackedUp: false
    property bool backedUpBeforeQuit: false
    // A due backup that couldn't start yet (a sidecar write still being recorded) starts once it can.
    property bool quitWhenBackupCanStart: false
    property url restoreSource

    Connections {
        target: backend
        property int selectedRow: -1
        function onChanged() {
            // A later edit replaces the too-dark message; other changes, like export progress, don't.
            if (win.neutralTooDark && win.editState() !== win.neutralTooDarkValues)
                win.neutralTooDark = false
            if (win.colorRefused && win.editState() !== win.colorRefusedValues)
                win.colorRefused = 0
            if (!backend.sourceReady) {
                win.cropping = false
                win.endPicking()
            }
            if (selectedRow !== backend.selected) {
                selectedRow = backend.selected
                win.actualPixels = false
                win.endPicking()
                win.neutralTooDark = false
                win.colorRefused = 0
            }
        }
        function onStatusChanged(code) {
            win.statusCode = code
            win.skippedDuplicates = 0
            win.unreadableSidecars = 0
            win.differingSidecars = 0
            win.copiedPhotos = -1
            win.failedCopies = 0
            win.copyCancelled = false
            win.batchResult = { written: -1, skipped: 0, failed: 0, cancelled: false }
            win.pickerError = ""
            win.pasteMessage = ""
        }
        function onBatchExportFinished(written, skipped, failed, cancelled) {
            win.batchResult = { written: written, skipped: skipped, failed: failed, cancelled: cancelled }
        }
        function onBatchExportChanged() {
            // A starting export shows its queue.
            if (backend.batchExportActive && !win.batchExportWasActive)
                exportQueue.open()
            win.batchExportWasActive = backend.batchExportActive
            if (win.quitWhenExportFinishes && !backend.batchExportActive) {
                win.quitWhenExportFinishes = false
                Qt.callLater(win.close)
            }
        }
        function onImportDuplicatesSkipped(count) { win.skippedDuplicates = count }
        function onImportSidecarNotes(unreadable, differing) {
            win.unreadableSidecars = unreadable
            win.differingSidecars = differing
        }
        function onImportDestinationSelected(path) {
            if (importDialog.visible && importDialog.copyMode)
                importDialog.destination = path
            else if (watchFoldersDialog.visible && watchFoldersDialog.copyMode)
                watchFoldersDialog.destination = path
        }
        function onWatchFolderSelected(path) {
            if (watchFoldersDialog.visible)
                watchFoldersDialog.folder = path
        }
        function onCopyImportFinished(completed, failed, cancelled) {
            win.copiedPhotos = completed
            win.failedCopies = failed
            win.copyCancelled = cancelled
        }
        function onCopyImportChanged() {
            if (win.quitWhenCopyFinishes && !backend.copyImportActive) {
                win.quitWhenCopyFinishes = false
                Qt.callLater(win.close)
            }
        }
        function onPickerFailed(message) { win.pickerError = message }
        function onImportSelectionReady(urls) {
            if (!win.canImport || urls.length === 0)
                return
            importDialog.selectedUrls = urls
            importDialog.open()
        }
        function onImportFolderScanned(files) {
            if (!win.canImport || files.length === 0)
                return
            importDialog.folderFiles = files
            importDialog.open()
        }
        function onCatalogRestoreSelected(url) {
            if (!backend.canRestoreCatalog)
                return
            win.restoreSource = url
            restoreDialog.open()
        }
        function onCatalogRestored() {
            win.original = false
            win.cropping = false
            win.actualPixels = false
            win.openedFromLibrary = false
        }
        // Another catalog is open (issue #243): nothing of the closed one stays in view.
        function onCatalogSwitched() {
            win.original = false
            win.cropping = false
            win.actualPixels = false
            win.openedFromLibrary = false
            if (library.reviewing)
                library.closeReview()
        }
        function onBackupFolderSelected(path) {
            if (backupScheduleDialog.visible)
                backupScheduleDialog.folder = path
        }
        function onCatalogAvailabilityChanged() {
            if (win.quitWhenBackupCanStart && backend.canBackupCatalog) {
                win.quitWhenBackupCanStart = false
                Qt.callLater(win.close)
            }
        }
        function onScheduledBackupFinished(path, error) {
            if (!win.quitWhenBackedUp)
                return
            win.quitWhenBackedUp = false
            win.backedUpBeforeQuit = true
            // A failed backup stays on screen with its error; closing again quits without one.
            if (!error)
                Qt.callLater(win.close)
        }
        function onCatalogChanged() {
            if (win.quitWhenSaved && !backend.catalogSaving) {
                win.quitWhenSaved = false
                Qt.callLater(win.close)
            }
        }
    }
    // Develop's side panels (issue #254). The photo keeps 400 pixels: where both panels don't fit beside
    // it, one shows at a time, and which is not part of the saved layout.
    readonly property real sideRoom: content.width - 416
    readonly property bool bothSidesFit: sideRoom >= workspace.leftMinimum + workspace.rightMinimum
    property string narrowSide: "right"
    function chooseNarrowSide() { narrowSide = workspace.developRightOpen ? "right" : "left" }
    onBothSidesFitChanged: if (!bothSidesFit) chooseNarrowSide()
    Component.onCompleted: chooseNarrowSide()
    readonly property bool leftShown: workspace.developLeftOpen && (bothSidesFit || narrowSide === "left")
    readonly property bool rightShown: workspace.developRightOpen && (bothSidesFit || narrowSide === "right")
    readonly property real rightWidth: Math.max(workspace.rightMinimum,
        Math.min(workspace.developRightWidth, sideRoom - (leftShown ? workspace.leftMinimum : 0)))
    readonly property real leftWidth: Math.max(workspace.leftMinimum,
        Math.min(workspace.developLeftWidth, sideRoom - (rightShown ? rightWidth : 0)))
    function toggleLeft() {
        const show = !leftShown
        if (show)
            narrowSide = "left"
        workspace.developLeftOpen = show
    }
    function toggleRight() {
        const show = !rightShown
        if (show)
            narrowSide = "right"
        workspace.developRightOpen = show
    }
    // A section's key expands or collapses it, showing its panel first when that is hidden.
    function toggleSection(number) {
        const names = showLibrary ? ["folders", "albums", "collections"]
            : ["develop", "color", "effects", "info", "presets", "snapshots", "versions", "history"]
        const name = names[number - 1]
        if (showLibrary && library.reviewing)
            return
        const right = !showLibrary && number <= 4
        const shown = showLibrary ? workspace.libraryLeftOpen
            : right ? rightShown && adjustmentPanel.tool === "" : leftShown
        const expand = !shown || !workspace.sections[name]
        if (right)
            adjustmentPanel.tool = ""
        if (showLibrary)
            workspace.libraryLeftOpen = true
        else if (right && !rightShown)
            toggleRight()
        else if (!right && !leftShown)
            toggleLeft()
        workspace.setSection(name, expand)
    }
    // G and the Library button: the grid, on the open photo.
    function openLibrary() {
        if (!showLibrary)
            toggleLibrary()
        else if (library.reviewing)
            library.closeReview()
    }
    // D and the Develop button: the first marked photo, with the filmstrip showing the marked ones (issue
    // #291), or with none marked the photo the grid is on.
    function openDevelop() {
        if (!showLibrary)
            return
        const marked = library.markedKeys()
        if (marked.length > 0) {
            library.openPhoto(marked[0])
            if (!showLibrary)
                backend.markedModel.keys = marked
            return
        }
        const key = library.reviewing ? "" : library.currentKey
        if (key !== "" && key !== backend.photoKey) {
            library.openPhoto(key)
            return
        }
        if (library.reviewing)
            library.closeReview()
        toggleLibrary()
    }
    function toggleLibrary() {
        if (showLibrary && library.reviewing) {
            library.closeReview()
            return
        }
        if (showLibrary)
            library.rememberPosition()
        openedFromLibrary = false
        actualPixels = false
        if (!showLibrary)
            library.follow(backend.photoKey)
        else if (backend.markedModel.keys.length > 0) {
            // Back to the open photo: the filmstrip follows the marks as they are now.
            const marked = library.markedKeys()
            backend.markedModel.keys = marked.includes(backend.photoKey) ? marked : []
        }
        showLibrary = !showLibrary
    }

    function importPhotos() { backend.openPicker() }
    function exportPhoto() { exportDialog.start(false) }
    function exportShown() { exportDialog.start(true) }
    function rotatePhoto(clockwise) {
        win.original = false
        backend.rotate(clockwise)
    }
    function startCrop() {
        win.endPicking()
        win.original = false
        win.actualPixels = false
        photoView.cropSelection = backend.cropRect
        photoView.loadCropAspect(backend.cropAspect)
        win.cropping = true
        photoView.fitLoadedAspect()
        photoView.loadGeometry()
    }
    function applyCrop() {
        photoView.commitCropTools()
        backend.applyCropGeometry(photoView.cropSelection, photoView.cropAspectWidth, photoView.cropAspectHeight,
                                  photoView.geometry())
        win.cropping = false
    }
    function discardAndQuit() {
        win.discardConfirmed = true
        win.close()
    }

    onClosing: function(event) {
        // Stops after the photo being written, then closes.
        if (backend.batchExportActive) {
            event.accepted = false
            win.quitWhenExportFinishes = true
            backend.cancelBatchExport()
            return
        }
        if (backend.copyImportActive) {
            event.accepted = false
            win.quitWhenCopyFinishes = true
            backend.cancelCopyImport()
            return
        }
        if (backend.catalogTransfer) {
            event.accepted = false
            return
        }
        backend.finishAdjustment()
        if (discardConfirmed)
            return
        if (backend.catalogSaving) {
            event.accepted = false
            win.quitWhenSaved = true
        } else if (backend.catalogSaveError) {
            event.accepted = false
            catalogQuit.open()
        } else if (!backend.catalogEnabled && backend.dirty) {
            event.accepted = false
            discard.open()
        } else if (!win.backedUpBeforeQuit && backend.catalogBackupDue()) {
            // Due by the schedule: written without asking, then the window closes (issue #243).
            event.accepted = false
            if (backend.backUpCatalogIfDue())
                win.quitWhenBackedUp = true
            else
                win.quitWhenBackupCanStart = true
        }
    }

    WindowShortcuts {
        canSwitchView: win.canSwitchView
        canImport: win.canImport
        canEdit: win.canEdit
        cropping: win.cropping
        showLibrary: win.showLibrary
        openedFromLibrary: win.openedFromLibrary
        // A tooltip is a popup too, but it takes no keys (issue #255).
        popupOpen: win.Overlay.overlay.visible
                   && !(content.ToolTip.toolTip.visible && win.Overlay.overlay.visibleChildren.length === 1)
        dialogOpen: help.opened || discard.opened || pasteDialog.opened || presetsDialog.opened
                    || metadataPresetsDialog.opened || watchFoldersDialog.opened || backupScheduleDialog.opened
        typing: (win.activeFocusItem instanceof TextInput || win.activeFocusItem instanceof TextEdit)
                && !win.activeFocusItem.readOnly
        albumDialogOpen: library.albumDialogOpen
        showingMasks: !win.showLibrary && adjustmentPanel.showingMasks
        onToggleLibrary: win.toggleLibrary()
        onImportPhotos: win.importPhotos()
        onExportPhoto: win.exportPhoto()
        onCopySettings: win.copySettings()
        onPasteSettings: win.pasteSettings()
        onExportShown: win.exportShown()
        onToggleOriginal: win.original = !win.original
        onRotatePhoto: function(clockwise) { win.rotatePhoto(clockwise) }
        onStartCrop: win.startCrop()
        onApplyCrop: win.applyCrop()
        pickingNeutral: win.picking
        onCancelPickNeutral: win.endPicking()
        onCancelCrop: win.cropping = false
        onSwapCropAspect: photoView.swapCropAspect()
        onCycleCropGuide: photoView.cycleCropGuide()
        onSwitchSection: {
            // Shows a hidden panel first, where it was.
            if (win.rightShown)
                adjustmentPanel.switchSection()
            else
                win.toggleRight()
        }
        onOpenLibrary: win.openLibrary()
        onOpenDevelop: win.openDevelop()
        onToggleLeftPanel: {
            if (!win.showLibrary)
                leftSide.toggle()
            else if (!library.reviewing)
                library.togglePanel()
        }
        onToggleRightPanel: rightSide.toggle()
        onToggleFilmstrip: if (win.hasSelection) workspace.filmstripOpen = !workspace.filmstripOpen
        onToggleSection: number => win.toggleSection(number)
        onToggleClipping: win.showClipping = !win.showClipping
        onToggleMaskOverlay: win.showMaskOverlay = !win.showMaskOverlay
        painting: !win.showLibrary && adjustmentPanel.showingMasks && adjustmentPanel.brushChosen
                  && !adjustmentPanel.drawingBox
        drawingBox: !win.showLibrary && adjustmentPanel.showingMasks && adjustmentPanel.drawingBox
        onCancelObjectBox: adjustmentPanel.cancelObjectBox()
        onResizeBrush: function(larger) { adjustmentPanel.resizeBrush(larger) }
        retouching: !win.showLibrary && adjustmentPanel.showingRetouch && photoView.retouchShown
        onResizeSpot: function(larger) { adjustmentPanel.resizeSpot(larger) }
        onDeleteSpot: adjustmentPanel.deleteSpot()
        showingRetouch: !win.showLibrary && adjustmentPanel.showingRetouch
        onToggleVisualizeSpots: win.visualizeSpots = !win.visualizeSpots
        onShowHelp: help.open()
        onQuit: win.close()
    }

    Item {
        anchors.fill: parent

        ColumnLayout {
            id: content
            anchors.fill: parent
            anchors.margins: win.compact ? theme.spacing.m : theme.spacing.l
            spacing: theme.spacing.m

            EditorToolbar {
                Layout.fillWidth: true
                showLibrary: win.showLibrary
                canSwitchView: win.canSwitchView
                canImport: win.canImport
                canEdit: win.canEdit
                cropping: win.cropping
                onOpenLibrary: win.openLibrary()
                onOpenDevelop: win.openDevelop()
                onImportPhotos: win.importPhotos()
                onExportPhoto: win.exportPhoto()
                onExportShown: win.exportShown()
                onShowShortcuts: help.open()
                onShowWatchFolders: watchFoldersDialog.open()
                onShowBackupSchedule: backupScheduleDialog.open()
            }

            LibraryGrid {
                id: library
                objectName: "library"
                Layout.fillWidth: true
                Layout.fillHeight: true
                visible: win.showLibrary
                editor: backend
                onPasteToMarked: win.pasteSettings()
                onPresetsToMarked: win.showPresets()
                onMetadataPresetsToMarked: {
                    if (library.reviewKeys.length > 0)
                        metadataPresetsDialog.openFor(library.reviewKeys)
                }
                onUndoPaste: win.undoPaste()
                // "Moved to the trash." doesn't stay beside why Undo was refused.
                onFileMessageChanged: if (fileMessage !== "" && win.statusCode === 36) win.statusCode = 0
                onCopyMarked: {
                    const made = backend.createVirtualCopies(library.reviewKeys)
                    win.pasteMessage = made < 0 ? qsTr("Virtual copies can't be made right now.")
                                                : qsTr("Virtual copies made: %1.").arg(made)
                }
                onPhotoActivated: function(sourceRow) {
                    if (backend.catalogTransfer)
                        return
                    backend.select(sourceRow)
                    backend.markedModel.keys = []
                    win.original = false
                    win.actualPixels = false
                    win.openedFromLibrary = true
                    win.showLibrary = false
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 0
                visible: !win.showLibrary

                SidePanel {
                    id: leftSide
                    onLeft: true
                    // While cropping, only the photo and the crop tools show (issue #173).
                    visible: !win.cropping
                    shown: win.leftShown
                    panelWidth: win.leftWidth
                    panelName: qsTr("left panel")
                    railName: "showDevelopLeft"
                    gripName: "developLeftGrip"
                    hideButton: developPanel.hideButton
                    onToggled: win.toggleLeft()
                    onResized: width => workspace.developLeftWidth = width

                    DevelopPanel {
                        id: developPanel
                        objectName: "developPanel"
                        anchors.fill: parent
                        canEdit: win.canEdit
                        onHide: leftSide.toggle()
                        onAdjusting: win.original = false
                        onShowPresets: win.showPresets()
                        onPresetApplied: changed => win.presetApplied(changed)
                    }
                }

                PhotoView {
                    id: photoView
                    objectName: "photoView"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    hasPhoto: win.hasPhoto
                    hasSelection: win.hasSelection
                    canImport: win.canImport
                    cropping: win.cropping
                    original: win.original
                    actualPixels: win.actualPixels
                    wantsDetail: win.wantsDetail
                    picking: win.picking
                    showClipping: win.showClipping
                    maskIndex: adjustmentPanel.showingMasks ? adjustmentPanel.chosenMask : -1
                    maskPart: adjustmentPanel.chosenMaskPart
                    painting: adjustmentPanel.showingMasks && adjustmentPanel.brushChosen
                    drawingBox: adjustmentPanel.showingMasks && adjustmentPanel.drawingBox
                    objectBox: adjustmentPanel.objectBox
                    onObjectBoxMoved: function(box) { adjustmentPanel.moveObjectBox(box) }
                    onObjectBoxConfirmed: adjustmentPanel.confirmObjectBox()
                    brushRadius: adjustmentPanel.brushRadius
                    brushFeather: adjustmentPanel.brushFeather
                    brushFlow: adjustmentPanel.brushFlow
                    brushErase: adjustmentPanel.brushErase
                    showMaskOverlay: win.showMaskOverlay
                    retouching: adjustmentPanel.showingRetouch
                    retouchEditable: adjustmentPanel.retouchEditable
                    spotIndex: adjustmentPanel.chosenSpot
                    spotRadius: adjustmentPanel.spotRadius
                    visualizeSpots: win.visualizeSpots
                    spotThreshold: adjustmentPanel.spotThreshold
                    showDepth: adjustmentPanel.showingEffects && win.visualizeDepth && backend.lensBlur.present
                    depthBrush: adjustmentPanel.showingEffects && backend.lensBlur.present ? adjustmentPanel.depthBrush : -1
                    depthBrushRadius: adjustmentPanel.depthBrushRadius
                    depthBrushFeather: adjustmentPanel.depthBrushFeather
                    depthBrushFlow: adjustmentPanel.depthBrushFlow
                    depthBrushErase: adjustmentPanel.depthBrushErase
                    onSpotChosen: function(index) { adjustmentPanel.chooseSpot(index) }
                    onSpotPlaced: function(x, y) { adjustmentPanel.placeSpot(x, y) }
                    onAdjusting: win.original = false
                    // Qt 6.11 exposes the window ratio, including fractional Wayland scaling.
                    pixelRatio: win["devicePixelRatio"] ?? Screen.devicePixelRatio
                    onImportPhotos: win.importPhotos()
                    onApplyCrop: win.applyCrop()
                    onCancelCrop: win.cropping = false
                    onToggleActualPixels: win.actualPixels = !win.actualPixels
                    onToggleOriginal: win.original = !win.original
                    onPicked: function(x, y) {
                        const neutral = win.pickingNeutral
                        const focus = win.pickingFocus
                        win.endPicking()
                        win.original = false
                        if (focus) {
                            backend.focusAt(x, y)
                        } else if (neutral) {
                            win.neutralTooDark = backend.sampleWhiteBalance(x, y) === 1
                        } else {
                            const result = backend.sampleColor(x, y)
                            win.colorRefused = result === 1 || result === 2 ? result : 0
                            if (result === 0)
                                adjustmentPanel.chooseLastSample()
                        }
                    }
                }

                SidePanel {
                    id: rightSide
                    onLeft: false
                    // While cropping, the crop tools take its place (issue #173).
                    visible: !win.cropping
                    shown: win.rightShown
                    panelWidth: win.rightWidth
                    panelName: qsTr("right panel")
                    railName: "showDevelopRight"
                    gripName: "developRightGrip"
                    hideButton: adjustmentPanel.hideButton
                    onToggled: win.toggleRight()
                    onResized: width => workspace.developRightWidth = width

                    AdjustmentPanel {
                        id: adjustmentPanel
                        objectName: "adjustmentPanel"
                        anchors.fill: parent
                        onHide: rightSide.toggle()
                        canEdit: win.canEdit
                        cropping: win.cropping
                        compact: win.compact
                        onAdjusting: win.original = false
                        onStartCrop: win.startCrop()
                        onCopySettings: win.copySettings()
                        onPasteSettings: win.pasteSettings()
                        onShowMetadataPresets: metadataPresetsDialog.openFor([])
                        showClipping: win.showClipping
                        onToggleClipping: win.showClipping = !win.showClipping
                        showMaskOverlay: win.showMaskOverlay
                        onToggleMaskOverlay: win.showMaskOverlay = !win.showMaskOverlay
                        visualizeSpots: win.visualizeSpots
                        onToggleVisualizeSpots: win.visualizeSpots = !win.visualizeSpots
                        onRotate: function(clockwise) { win.rotatePhoto(clockwise) }
                        pickingNeutral: win.pickingNeutral
                        neutralTooDark: win.neutralTooDark
                        pickingColor: win.pickingColor
                        colorRefused: win.colorRefused
                        // Each picker belongs to its section: hiding its button ends picking.
                        onShowingDevelopChanged: if (!showingDevelop) win.pickingNeutral = false
                        onShowingColorChanged: if (!showingColor) win.pickingColor = false
                        onShowingEffectsChanged: if (!showingEffects) win.pickingFocus = false
                        pickingFocus: win.pickingFocus
                        visualizeDepth: win.visualizeDepth
                        onToggleVisualizeDepth: win.visualizeDepth = !win.visualizeDepth
                        onTogglePickFocus: {
                            win.actualPixels = false
                            win.original = false
                            win.pickingNeutral = false
                            win.pickingColor = false
                            win.pickingFocus = !win.pickingFocus
                        }
                        onTogglePickNeutral: {
                            win.neutralTooDark = false
                            win.actualPixels = false
                            win.original = false
                            win.pickingColor = false
                            win.pickingNeutral = !win.pickingNeutral
                        }
                        onToggleSampleColor: {
                            win.colorRefused = 0
                            win.actualPixels = false
                            win.original = false
                            win.pickingNeutral = false
                            win.pickingColor = !win.pickingColor
                        }
                    }
                }
            }

            Filmstrip {
                Layout.fillWidth: true
                room: Math.round(win.height / 5)
                visible: !win.showLibrary && win.hasSelection && !win.cropping
                cropping: win.cropping
                onPhotoSelected: win.original = false
            }

            CatalogErrors {
                Layout.fillWidth: true
                spacing: content.spacing
            }

            OperationStatus {
                Layout.fillWidth: true
                statusCode: win.statusCode
                skippedDuplicates: win.skippedDuplicates
                unreadableSidecars: win.unreadableSidecars
                differingSidecars: win.differingSidecars
                copiedPhotos: win.copiedPhotos
                failedCopies: win.failedCopies
                copyCancelled: win.copyCancelled
                batchResult: win.batchResult
                savingBeforeQuit: win.quitWhenSaved
                pickerError: win.pickerError
                pasteMessage: win.pasteMessage
                onShowQueue: exportQueue.open()
            }
        }
    }

    HelpDialog { id: help }

    ImportDialog {
        id: importDialog
        pickerError: win.pickerError
        onChooseDestination: {
            win.pickerError = ""
            backend.chooseImportDestination()
        }
    }

    ExportDialog { id: exportDialog }

    ExportQueueDialog { id: exportQueue }

    RestoreCatalogDialog {
        id: restoreDialog
        source: win.restoreSource
    }

    CatalogQuitDialog {
        id: catalogQuit
        onDiscardConfirmed: win.discardAndQuit()
        onRetrySaveRequested: {
            win.quitWhenSaved = true
            backend.retryCatalogSave()
        }
    }

    PasteDialog {
        id: pasteDialog
        onPasted: function(changed) {
            // Refused (-1), as during a catalog transfer, which shows its own status.
            if (changed < 0)
                return
            const pasted = changed > 0 ? qsTr("Settings pasted to photos (%1).").arg(changed)
                                       : qsTr("Nothing to change: the photos already have these settings.")
            // A camera profile goes only onto RAWs from its camera (issue #144).
            const skipped = backend.lastPasteProfileSkipped()
            // A lens profile goes only onto photos whose own lens matches it (issue #18).
            const lensSkipped = backend.lastPasteLensProfileSkipped()
            // Masks from a newer Photo Lab are neither copied nor replaced (issue #22).
            const masksSkipped = backend.lastPasteMasksSkipped()
            // And heal and clone spots from a newer Photo Lab (issue #24).
            const retouchSkipped = backend.lastPasteRetouchSkipped()
            win.pasteMessage = pasted
                + (skipped > 0 ? " " + qsTr("The camera profile wasn't pasted onto photos from another camera or that aren't camera RAW (%1).").arg(skipped) : "")
                + (lensSkipped > 0 ? " " + qsTr("The lens profile wasn't pasted onto photos it can't be applied to, for another lens or without a focal length (%1); they keep their own.").arg(lensSkipped) : "")
                + (masksSkipped > 0 ? " " + qsTr("The masks weren't pasted where the copied photo or the photo has masks from a newer Photo Lab, which are kept as they are (%1).").arg(masksSkipped) : "")
                + (retouchSkipped > 0 ? " " + qsTr("The heal and clone spots weren't pasted where the copied photo or the photo has spots from a newer Photo Lab, which are kept as they are (%1).").arg(retouchSkipped) : "")
        }
    }

    PresetsDialog {
        id: presetsDialog
        onPresetApplied: function(changed) { win.presetApplied(changed) }
    }

    // Metadata presets (issue #235), for the shown photo or the marked ones.
    MetadataPresetsDialog {
        id: metadataPresetsDialog
        objectName: "metadataPresetsDialog"
        onPresetApplied: function(changed) {
            win.pasteMessage = changed > 0 ? qsTr("Metadata preset applied to photos (%1).").arg(changed)
                                           : qsTr("Nothing to change: the photos already have these fields.")
        }
    }

    // Watch folders (issue #240), from the Catalog menu.
    WatchFoldersDialog {
        id: watchFoldersDialog
    }

    // Scheduled catalog backups (issue #243), from the Catalog menu.
    BackupScheduleDialog {
        id: backupScheduleDialog
    }

    DiscardDialog {
        id: discard
        onDiscardConfirmed: win.discardAndQuit()
    }
}
