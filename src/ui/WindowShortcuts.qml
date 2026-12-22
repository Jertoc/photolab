import QtQuick

// The window's keyboard shortcuts. Each Shortcut keeps the default window
// context, so it works wherever focus is in the window. Keep HelpDialog's list
// in step with these.
Item {
    id: shortcuts
    property bool canSwitchView: false
    property bool canImport: false
    property bool canEdit: false
    property bool cropping: false
    property bool pickingNeutral: false
    property bool showLibrary: false
    property bool openedFromLibrary: false
    // Help or the discard confirmation is open.
    property bool dialogOpen: false
    // A field that takes text or a number has the focus: single keys are its own.
    property bool typing: false
    // A dialog, a menu, or an open list is over the window: the layout's keys wait.
    property bool popupOpen: false
    readonly property bool layoutKeys: !typing && !popupOpen && !dialogOpen && !albumDialogOpen && !cropping
    property bool albumDialogOpen: false
    // Masks is open (issue #22), where O shows the chosen mask's overlay.
    property bool showingMasks: false
    // A brush mask is chosen there (slice 2): [ and ] size the brush. The curve editor's [ and ],
    // which choose its points, are in the Develop section, never shown at the same time.
    property bool painting: false
    // Retouch is open (issue #24) with its spots over the photo: [ and ] size the chosen spot,
    // or the next one, and Delete deletes the chosen spot.
    property bool retouching: false
    // Retouch is open, the spots or not (Original): A turns Visualize spots on or off (slice 2).
    property bool showingRetouch: false
    // Select object's box tool shows on the photo (issue #23 slice 4): Escape cancels it.
    property bool drawingBox: false

    signal toggleLibrary()
    signal importPhotos()
    signal exportPhoto()
    signal exportShown()
    signal toggleOriginal()
    signal rotatePhoto(bool clockwise)
    signal startCrop()
    signal applyCrop()
    signal cancelCrop()
    signal swapCropAspect()
    signal cycleCropGuide()
    signal cancelPickNeutral()
    signal cancelObjectBox()
    signal switchSection()
    // The modules and the layout (issue #254).
    signal openLibrary()
    signal openDevelop()
    signal toggleLeftPanel()
    signal toggleRightPanel()
    signal toggleFilmstrip()
    // The section by its number: Develop's right sections, then its left ones; or the Library's.
    signal toggleSection(int number)
    signal toggleClipping()
    signal toggleMaskOverlay()
    signal resizeBrush(bool larger)
    signal resizeSpot(bool larger)
    signal deleteSpot()
    signal toggleVisualizeSpots()
    signal showHelp()
    signal copySettings()
    signal pasteSettings()
    signal quit()

    Shortcut { sequence: "Ctrl+L"; enabled: shortcuts.canSwitchView && !shortcuts.dialogOpen; onActivated: shortcuts.toggleLibrary() }
    Shortcut { sequence: "G"; autoRepeat: false; enabled: shortcuts.canSwitchView && shortcuts.layoutKeys; onActivated: shortcuts.openLibrary() }
    Shortcut { sequence: "D"; autoRepeat: false; enabled: shortcuts.canSwitchView && shortcuts.layoutKeys; onActivated: shortcuts.openDevelop() }
    Shortcut { sequence: "F6"; autoRepeat: false; enabled: !shortcuts.showLibrary && shortcuts.layoutKeys; onActivated: shortcuts.toggleFilmstrip() }
    Shortcut { sequence: "F7"; autoRepeat: false; enabled: shortcuts.layoutKeys; onActivated: shortcuts.toggleLeftPanel() }
    Shortcut { sequence: "F8"; autoRepeat: false; enabled: !shortcuts.showLibrary && shortcuts.layoutKeys; onActivated: shortcuts.toggleRightPanel() }
    Instantiator {
        model: 8
        delegate: Shortcut {
            required property int index
            sequence: "Ctrl+" + (index + 1)
            autoRepeat: false
            enabled: shortcuts.layoutKeys && (!shortcuts.showLibrary || index < 3)
            onActivated: shortcuts.toggleSection(index + 1)
        }
    }
    Shortcut { sequence: "Ctrl+O"; enabled: shortcuts.canImport; onActivated: shortcuts.importPhotos() }
    Shortcut { sequence: "Ctrl+S"; enabled: shortcuts.canEdit && !backend.busy && !shortcuts.cropping; onActivated: shortcuts.exportPhoto() }
    Shortcut { sequence: "Ctrl+Shift+S"; enabled: shortcuts.showLibrary && !backend.busy && !shortcuts.dialogOpen; onActivated: shortcuts.exportShown() }
    Shortcut { sequence: "Space"; autoRepeat: false; enabled: shortcuts.canEdit && !shortcuts.cropping && !shortcuts.dialogOpen && !shortcuts.typing; onActivated: shortcuts.toggleOriginal() }
    // Before/after and the reference pane (issue #16).
    Shortcut { sequence: "Y"; autoRepeat: false; enabled: shortcuts.canEdit && !shortcuts.cropping && !shortcuts.dialogOpen && !shortcuts.typing; onActivated: backend.toggleSideView(1) }
    Shortcut { sequence: "Shift+Y"; autoRepeat: false; enabled: shortcuts.canEdit && backend.referenceKey !== "" && backend.referenceKey !== backend.photoKey && !shortcuts.cropping && !shortcuts.dialogOpen && !shortcuts.typing; onActivated: backend.toggleSideView(2) }
    Shortcut { sequence: "Ctrl+Z"; enabled: shortcuts.canEdit && backend.canUndo && !shortcuts.cropping; onActivated: backend.undo() }
    Shortcut { sequence: "Ctrl+Shift+Z"; enabled: shortcuts.canEdit && backend.canRedo && !shortcuts.cropping; onActivated: backend.redo() }
    Shortcut { sequence: "Ctrl+Shift+C"; enabled: shortcuts.canEdit && !shortcuts.cropping && !shortcuts.dialogOpen && !shortcuts.typing; onActivated: shortcuts.copySettings() }
    Shortcut { sequence: "Ctrl+Shift+V"; enabled: backend.hasCopiedSettings && !backend.catalogTransfer && (shortcuts.canEdit || shortcuts.showLibrary) && !shortcuts.cropping && !shortcuts.dialogOpen && !shortcuts.typing && !shortcuts.albumDialogOpen; onActivated: shortcuts.pasteSettings() }
    Shortcut { sequence: "Ctrl+R"; enabled: shortcuts.canEdit && !shortcuts.cropping; onActivated: shortcuts.rotatePhoto(true) }
    Shortcut { sequence: "Ctrl+Shift+R"; enabled: shortcuts.canEdit && !shortcuts.cropping; onActivated: shortcuts.rotatePhoto(false) }
    Shortcut { sequence: "C"; enabled: shortcuts.canEdit && !backend.busy && !shortcuts.cropping && !shortcuts.dialogOpen && !shortcuts.typing; onActivated: shortcuts.startCrop() }
    Shortcut { sequences: ["Return", "Enter"]; enabled: shortcuts.cropping && !shortcuts.dialogOpen; onActivated: shortcuts.applyCrop() }
    Shortcut { sequence: "Escape"; enabled: shortcuts.cropping && !shortcuts.dialogOpen; onActivated: shortcuts.cancelCrop() }
    Shortcut { sequence: "X"; enabled: shortcuts.cropping && !shortcuts.dialogOpen && !shortcuts.typing; onActivated: shortcuts.swapCropAspect() }
    Shortcut { sequence: "O"; enabled: shortcuts.cropping && !shortcuts.dialogOpen && !shortcuts.typing; onActivated: shortcuts.cycleCropGuide() }
    Shortcut { sequence: "Escape"; enabled: shortcuts.pickingNeutral && !shortcuts.cropping && !shortcuts.dialogOpen && !shortcuts.typing; onActivated: shortcuts.cancelPickNeutral() }
    Shortcut { sequence: "Escape"; enabled: shortcuts.drawingBox && !shortcuts.pickingNeutral && !shortcuts.cropping && !shortcuts.dialogOpen && !shortcuts.typing; onActivated: shortcuts.cancelObjectBox() }
    Shortcut { sequence: "Escape"; enabled: (shortcuts.showLibrary || shortcuts.openedFromLibrary) && !shortcuts.pickingNeutral && !shortcuts.drawingBox && !shortcuts.typing && shortcuts.canSwitchView && !shortcuts.dialogOpen; onActivated: shortcuts.toggleLibrary() }
    // O is the crop guide while cropping, the mask overlay (issue #22) while Masks is open.
    Shortcut { sequence: "O"; autoRepeat: false; enabled: shortcuts.canEdit && shortcuts.showingMasks && !shortcuts.cropping && !shortcuts.dialogOpen && !shortcuts.typing; onActivated: shortcuts.toggleMaskOverlay() }
    Shortcut { sequence: "["; enabled: shortcuts.canEdit && shortcuts.painting && !shortcuts.cropping && !shortcuts.dialogOpen && !shortcuts.typing; onActivated: shortcuts.resizeBrush(false) }
    Shortcut { sequence: "]"; enabled: shortcuts.canEdit && shortcuts.painting && !shortcuts.cropping && !shortcuts.dialogOpen && !shortcuts.typing; onActivated: shortcuts.resizeBrush(true) }
    Shortcut { sequence: "["; enabled: shortcuts.canEdit && shortcuts.retouching && !shortcuts.cropping && !shortcuts.dialogOpen && !shortcuts.typing; onActivated: shortcuts.resizeSpot(false) }
    Shortcut { sequence: "]"; enabled: shortcuts.canEdit && shortcuts.retouching && !shortcuts.cropping && !shortcuts.dialogOpen && !shortcuts.typing; onActivated: shortcuts.resizeSpot(true) }
    Shortcut { sequence: "Delete"; enabled: shortcuts.canEdit && shortcuts.retouching && !shortcuts.cropping && !shortcuts.dialogOpen && !shortcuts.typing; onActivated: shortcuts.deleteSpot() }
    Shortcut { sequence: "A"; autoRepeat: false; enabled: shortcuts.canEdit && shortcuts.showingRetouch && !shortcuts.cropping && !shortcuts.dialogOpen && !shortcuts.typing; onActivated: shortcuts.toggleVisualizeSpots() }
    Shortcut { sequence: "J"; autoRepeat: false; enabled: shortcuts.canEdit && !shortcuts.cropping && !shortcuts.dialogOpen && !shortcuts.typing; onActivated: shortcuts.toggleClipping() }
    Shortcut { sequence: "E"; autoRepeat: false; enabled: !shortcuts.showLibrary && !shortcuts.cropping && !shortcuts.popupOpen && !shortcuts.dialogOpen && !shortcuts.typing; onActivated: shortcuts.switchSection() }
    Shortcut { sequence: "?"; enabled: !shortcuts.albumDialogOpen && !shortcuts.typing; onActivated: shortcuts.showHelp() }
    Shortcut { sequence: "Q"; enabled: !shortcuts.albumDialogOpen && !shortcuts.typing; onActivated: shortcuts.quit() }
}
