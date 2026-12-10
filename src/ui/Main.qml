import QtQuick
import QtQuick.Controls
import QtQuick.Window
import QtQuick.Controls.Material
import QtQuick.Layouts

ApplicationWindow {
    id: win
    width: 1160
    height: 760
    minimumWidth: 680
    minimumHeight: 540
    visible: true
    title: "Photo Lab"
    color: theme.background
    Material.theme: theme.light ? Material.Light : Material.Dark
    Material.accent: theme.accent
    Material.background: theme.background
    Material.foreground: theme.foreground

    readonly property color panel: Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.05))
    readonly property color line: Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.18))
    readonly property bool hasSelection: backend.selected >= 0
    readonly property bool hasPhoto: backend.sourceReady
    readonly property bool canEdit: !win.showLibrary && win.hasPhoto && !backend.catalogTransfer && !restoreDialog.opened
    readonly property bool canImport: !backend.busy && !backend.catalogLoadError && !win.cropping && !restoreDialog.opened && !importDialog.opened && !library.albumDialogOpen
    readonly property bool rightToLeft: Qt.application.layoutDirection === Qt.RightToLeft
    readonly property bool canSwitchView: !win.cropping && !backend.catalogTransfer && !backend.catalogLoadError && !restoreDialog.opened && !importDialog.opened && !library.albumDialogOpen
    readonly property bool compact: height < 660
    property bool showLibrary: false
    property bool openedFromLibrary: false
    property bool actualPixels: false
    readonly property bool wantsDetail: win.canEdit && !win.cropping && win.actualPixels
    onWantsDetailChanged: backend.setDetailZoom(wantsDetail, original)
    onOriginalChanged: backend.setDetailZoom(wantsDetail, original)
    property bool original: false
    property bool cropping: false
    property int statusCode: 0
    property int skippedDuplicates: 0
    property int copiedPhotos: -1
    property int failedCopies: 0
    property bool copyCancelled: false
    property bool quitWhenCopyFinishes: false
    property string pickerError: ""
    property bool discardConfirmed: false
    property bool quitWhenSaved: false
    property url restoreSource

    component ActionButton: Button {
        id: action
        Material.roundedScale: theme.radius
        padding: 10
        topInset: 5
        bottomInset: 5
        background: Rectangle {
            radius: theme.radius
            border.color: action.activeFocus ? theme.accent : win.line
            color: action.enabled && action.highlighted ? theme.accent
                : action.hovered || action.pressed ? win.line : win.panel
        }
        contentItem: Label {
            text: action.text
            color: action.highlighted && action.enabled ? theme.accentForeground : theme.foreground
            opacity: action.enabled ? 1 : 0.5
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }
    }

    component AdjustmentTab: TabButton {
        id: tab
        height: effectTabs.height
        padding: 0
        Material.roundedScale: theme.radius
        contentItem: Label {
            text: tab.text
            color: tab.checked ? theme.accent : theme.foreground
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }
        background: Rectangle {
            color: tab.activeFocus || tab.hovered ? win.line : "transparent"
            radius: theme.radius
        }
    }

    Connections {
        target: backend
        property int selectedRow: -1
        function onChanged() {
            if (!backend.sourceReady)
                win.cropping = false
            if (selectedRow !== backend.selected) {
                selectedRow = backend.selected
                win.actualPixels = false
            }
        }
        function onStatusChanged(code) {
            win.statusCode = code
            win.skippedDuplicates = 0
            win.copiedPhotos = -1
            win.failedCopies = 0
            win.copyCancelled = false
            win.pickerError = ""
        }
        function onImportDuplicatesSkipped(count) { win.skippedDuplicates = count }
        function onImportDestinationSelected(path) {
            if (importDialog.visible && importDialog.copyMode)
                importDialog.destination = path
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
        function onCatalogChanged() {
            if (win.quitWhenSaved && !backend.catalogSaving) {
                win.quitWhenSaved = false
                Qt.callLater(win.close)
            }
        }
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
        showLibrary = !showLibrary
    }

    function importPhotos() { backend.openPicker() }
    function exportPhoto() { backend.exportCurrent() }
    function rotatePhoto(clockwise) {
        win.original = false
        backend.rotate(clockwise)
    }
    function startCrop() {
        win.original = false
        win.actualPixels = false
        cropOverlay.selection = backend.cropRect
        win.cropping = true
    }
    function applyCrop() {
        backend.applyCrop(cropOverlay.selection)
        win.cropping = false
    }

    onClosing: function(event) {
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
        }
    }

    Shortcut { sequence: "Ctrl+L"; enabled: win.canSwitchView && !help.opened && !discard.opened; onActivated: win.toggleLibrary() }
    Shortcut { sequence: "Ctrl+O"; enabled: win.canImport; onActivated: win.importPhotos() }
    Shortcut { sequence: "Ctrl+S"; enabled: win.canEdit && !backend.busy && !win.cropping; onActivated: win.exportPhoto() }
    Shortcut { sequence: "Space"; autoRepeat: false; enabled: win.canEdit && !win.cropping && !help.opened && !discard.opened; onActivated: win.original = !win.original }
    Shortcut { sequence: "Ctrl+Z"; enabled: win.canEdit && backend.canUndo && !win.cropping; onActivated: backend.undo() }
    Shortcut { sequence: "Ctrl+Shift+Z"; enabled: win.canEdit && backend.canRedo && !win.cropping; onActivated: backend.redo() }
    Shortcut { sequence: "Ctrl+R"; enabled: win.canEdit && !win.cropping; onActivated: win.rotatePhoto(true) }
    Shortcut { sequence: "Ctrl+Shift+R"; enabled: win.canEdit && !win.cropping; onActivated: win.rotatePhoto(false) }
    Shortcut { sequence: "C"; enabled: win.canEdit && !backend.busy && !win.cropping && !help.opened && !discard.opened; onActivated: win.startCrop() }
    Shortcut { sequences: ["Return", "Enter"]; enabled: win.cropping && !help.opened && !discard.opened; onActivated: win.applyCrop() }
    Shortcut { sequence: "Escape"; enabled: win.cropping && !help.opened && !discard.opened; onActivated: win.cropping = false }
    Shortcut { sequence: "Escape"; enabled: (win.showLibrary || win.openedFromLibrary) && !library.editingSearch && win.canSwitchView && !help.opened && !discard.opened; onActivated: win.toggleLibrary() }
    Shortcut { sequence: "E"; autoRepeat: false; enabled: !win.showLibrary && !help.opened && !discard.opened; onActivated: effectTabs.currentIndex = 1 - effectTabs.currentIndex }
    Shortcut { sequence: "?"; enabled: !library.albumDialogOpen && !library.editingSearch; onActivated: help.open() }
    Shortcut { sequence: "Q"; enabled: !library.albumDialogOpen && !library.editingSearch; onActivated: win.close() }

    Item {
        anchors.fill: parent
        LayoutMirroring.enabled: win.rightToLeft
        LayoutMirroring.childrenInherit: true

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: win.compact ? 14 : 20
            spacing: win.compact ? 8 : 12

            RowLayout {
                Layout.fillWidth: true
                spacing: 12
                Label { text: "Photo Lab"; font.pixelSize: 25; font.weight: Font.DemiBold }
                Item { Layout.fillWidth: true }
                ActionButton {
                    objectName: "libraryToggle"
                    text: win.showLibrary ? qsTr("Detail") : qsTr("Library")
                    enabled: win.canSwitchView
                    onClicked: win.toggleLibrary()
                }
                ActionButton { text: qsTr("Import"); enabled: win.canImport; onClicked: win.importPhotos() }
                ActionButton {
                    text: qsTr("Import folder")
                    enabled: win.canImport
                    onClicked: backend.chooseImportFolder()
                }
                ActionButton {
                    id: catalogButton
                    text: qsTr("Catalog")
                    visible: backend.catalogEnabled
                    enabled: !backend.busy && !win.cropping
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
                ActionButton { text: qsTr("Shortcuts"); onClicked: help.open() }
                ActionButton {
                    text: qsTr("Export")
                    highlighted: true
                    enabled: win.canEdit && !backend.busy && !win.cropping
                    onClicked: win.exportPhoto()
                }
            }

            LibraryGrid {
                id: library
                Layout.fillWidth: true
                Layout.fillHeight: true
                visible: win.showLibrary
                editor: backend
                panelColor: win.panel
                borderColor: win.line
                accentColor: theme.accent
                cornerRadius: theme.radius
                onPhotoActivated: function(sourceRow) {
                    if (backend.catalogTransfer)
                        return
                    backend.select(sourceRow)
                    win.original = false
                    win.actualPixels = false
                    win.openedFromLibrary = true
                    win.showLibrary = false
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 14
                visible: !win.showLibrary

                Rectangle {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    radius: theme.radius
                    border.color: win.line
                    color: win.panel

                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: 16
                        spacing: 12

                        Item {
                            Layout.fillWidth: true
                            Layout.fillHeight: true

                            Image {
                                id: preview
                                objectName: "fittedPhoto"
                                anchors.fill: parent
                                visible: (win.hasPhoto || backend.offlinePreviewReady) && !detailViewport.visible
                                fillMode: Image.PreserveAspectFit
                                cache: false
                                source: (win.hasPhoto || backend.offlinePreviewReady)
                                    ? "image://photos/" + (win.hasPhoto && win.original ? "original/" + backend.selected + "/" + backend.revision
                                    : (win.hasPhoto && win.cropping ? "crop/" : "edit/") + backend.revision) : ""
                            }

                            Flickable {
                                id: detailViewport
                                objectName: "detailViewport"
                                anchors.fill: parent
                                visible: win.wantsDetail && backend.detailReady
                                clip: true
                                boundsBehavior: Flickable.StopAtBounds
                                contentWidth: Math.max(width, detailPhoto.width)
                                contentHeight: Math.max(height, detailPhoto.height)
                                ScrollBar.horizontal: ScrollBar {}
                                ScrollBar.vertical: ScrollBar {}

                                onVisibleChanged: if (visible) Qt.callLater(centerPhoto)

                                function centerPhoto() {
                                    if (!visible)
                                        return
                                    contentX = (contentWidth - width) / 2
                                    contentY = (contentHeight - height) / 2
                                }

                                Image {
                                    id: detailPhoto
                                    objectName: "detailPhoto"
                                    x: (detailViewport.contentWidth - width) / 2
                                    y: (detailViewport.contentHeight - height) / 2
                                    // Qt 6.11 exposes the window ratio, including fractional Wayland scaling.
                                    readonly property real pixelRatio: win["devicePixelRatio"] ?? Screen.devicePixelRatio
                                    width: implicitWidth / pixelRatio
                                    height: implicitHeight / pixelRatio
                                    cache: false
                                    source: detailViewport.visible
                                        ? "image://photos/detail/" + backend.revision + "/" + win.original : ""
                                    onStatusChanged: if (status === Image.Ready) Qt.callLater(detailViewport.centerPhoto)
                                }
                            }

                            ColumnLayout {
                                anchors.centerIn: parent
                                width: Math.min(320, parent.width)
                                visible: !win.hasSelection && !backend.busy && !backend.catalogLoadError
                                spacing: 12
                                Label {
                                    Layout.fillWidth: true
                                    text: qsTr("Open a photo to start editing")
                                    font.pixelSize: 21
                                    wrapMode: Text.Wrap
                                    horizontalAlignment: Text.AlignHCenter
                                }
                                Label {
                                    Layout.fillWidth: true
                                    text: qsTr("Drop photos here or choose files to import.")
                                    opacity: 0.8
                                    wrapMode: Text.Wrap
                                    horizontalAlignment: Text.AlignHCenter
                                }
                                ActionButton {
                                    Layout.alignment: Qt.AlignHCenter
                                    text: qsTr("Import photos")
                                    highlighted: true
                                    enabled: !backend.busy
                                    onClicked: win.importPhotos()
                                }
                            }

                            ColumnLayout {
                                anchors.centerIn: parent
                                width: Math.min(380, parent.width)
                                visible: win.hasSelection && !win.hasPhoto && !backend.sourceMissing
                                Label {
                                    Layout.fillWidth: true
                                    text: qsTr("Loading the photo…")
                                    wrapMode: Text.Wrap
                                    horizontalAlignment: Text.AlignHCenter
                                }

                            }

                            DropArea {
                                anchors.fill: parent
                                enabled: win.canImport
                                onDropped: function(drop) {
                                    if (drop.hasUrls) {
                                        backend.importPhotos(drop.urls)
                                        drop.acceptProposedAction()
                                    }
                                }
                                Rectangle {
                                    anchors.fill: parent
                                    visible: parent.containsDrag
                                    color: "transparent"
                                    border.color: theme.accent
                                    border.width: 2
                                    radius: theme.radius
                                }
                            }
                            CropOverlay {
                                id: cropOverlay
                                objectName: "cropOverlay"
                                anchors.centerIn: preview
                                width: preview.paintedWidth
                                height: preview.paintedHeight
                                visible: win.cropping
                            }
                        }

                        Label {
                            Layout.fillWidth: true
                            visible: win.cropping
                            wrapMode: Text.Wrap
                            text: qsTr("Drag on the photo to select the area to keep.")
                        }

                        Flow {
                            Layout.fillWidth: true
                            visible: win.cropping
                            spacing: 6
                            ActionButton {
                                text: qsTr("Apply crop")
                                highlighted: true
                                enabled: cropOverlay.selection.width > 0 && cropOverlay.selection.height > 0
                                onClicked: win.applyCrop()
                            }
                            ActionButton {
                                text: qsTr("Clear crop")
                                onClicked: cropOverlay.selection = Qt.rect(0, 0, 1, 1)
                            }
                            ActionButton { text: qsTr("Cancel"); onClicked: win.cropping = false }
                        }

                        Label {
                            Layout.fillWidth: true
                            visible: win.wantsDetail && !backend.detailReady
                            wrapMode: Text.Wrap
                            text: backend.detailFailed ? qsTr("Full-resolution view unavailable.")
                                                        : qsTr("Loading the photo…")
                        }

                        Label {
                            Layout.fillWidth: true
                            visible: backend.sourceMissing
                            wrapMode: Text.Wrap
                            text: backend.sourceChanged
                                ? qsTr("This file changed since import, for example in another app. Use the changed file to keep editing it.")
                                : backend.offlinePreviewReady
                                ? qsTr("Showing a cached preview. Locate the original to edit or export at full resolution.")
                                : qsTr("The original is unavailable. Restore it to its saved location to edit or export.")
                        }

                        RowLayout {
                            visible: backend.sourceMissing
                            ActionButton {
                                objectName: "acceptChangedOriginal"
                                visible: backend.sourceChanged
                                enabled: backend.canBackupCatalog
                                text: qsTr("Use the changed file")
                                onClicked: backend.acceptChangedSource()
                            }
                            ActionButton {
                                objectName: "locateOriginal"
                                visible: backend.offlinePreviewReady
                                enabled: backend.canBackupCatalog
                                text: qsTr("Locate original")
                                onClicked: backend.chooseReplacement()
                            }
                            ActionButton {
                                enabled: !backend.catalogTransfer
                                text: qsTr("Reload original")
                                onClicked: backend.retrySource()
                            }
                        }

                        RowLayout {
                            visible: win.hasSelection && !win.cropping
                            Layout.fillWidth: true
                            Label {
                                Layout.fillWidth: true
                                text: backend.name
                                textFormat: Text.PlainText
                                elide: Text.ElideMiddle
                                font.weight: Font.DemiBold
                            }
                            Label {
                                opacity: 0.75
                                visible: parent.width > 365
                                text: {
                                    const language = translator.language
                                    return qsTr("%1 × %2").arg(backend.dimensions.width.toLocaleString(Qt.locale(), 'f', 0))
                                                           .arg(backend.dimensions.height.toLocaleString(Qt.locale(), 'f', 0))
                                }
                            }
                            ActionButton {
                                objectName: "detailZoom"
                                enabled: win.hasPhoto
                                text: win.actualPixels ? qsTr("Fit") : qsTr("1:1")
                                Accessible.name: win.actualPixels ? qsTr("Fit photo to view") : qsTr("Show actual pixels")
                                onClicked: win.actualPixels = !win.actualPixels
                            }
                            ActionButton {
                                objectName: "compare"
                                enabled: win.hasPhoto
                                text: win.original ? qsTr("Show edit") : qsTr("Show original")
                                onClicked: win.original = !win.original
                            }
                        }
                    }
                }

                Rectangle {
                    Layout.preferredWidth: win.width < 820 ? 225 : 272
                    Layout.fillHeight: true
                    radius: theme.radius
                    border.color: win.line
                    color: win.panel

                    ScrollView {
                        anchors.fill: parent
                        anchors.margins: win.compact ? 10 : 14
                        contentWidth: availableWidth
                        clip: true

                        ColumnLayout {
                            width: parent.width
                            spacing: win.compact ? 2 : 4
                            TabBar {
                                id: effectTabs
                                objectName: "adjustmentTabs"
                                Layout.fillWidth: true
                                Layout.preferredHeight: win.compact ? 30 : 36
                                background: Rectangle { color: win.panel; radius: theme.radius }

                                AdjustmentTab { text: qsTr("Develop") }
                                AdjustmentTab { text: qsTr("Effects") }
                            }
                            Label { text: qsTr("Histogram"); opacity: 0.8 }
                            Rectangle {
                                Layout.fillWidth: true
                                Layout.preferredHeight: win.compact ? 40 : 58
                                color: theme.background
                                radius: theme.radius
                                Canvas {
                                    id: graph
                                    anchors.fill: parent
                                    anchors.margins: 5
                                    property var bins: backend.histogram
                                    property color ink: theme.accent
                                    onBinsChanged: requestPaint()
                                    onInkChanged: requestPaint()
                                    onWidthChanged: requestPaint()
                                    onHeightChanged: requestPaint()
                                    onPaint: {
                                        const ctx = getContext("2d")
                                        ctx.clearRect(0, 0, width, height)
                                        ctx.fillStyle = ink
                                        const barWidth = width / bins.length
                                        for (let i = 0; i < bins.length; ++i) {
                                            const barHeight = Math.sqrt(bins[i]) * height
                                            ctx.fillRect(i * barWidth, height - barHeight, Math.max(1, barWidth - 1), barHeight)
                                        }
                                    }
                                }
                            }

                            Repeater {
                                // English labels from the adjustment table, in control order.
                                model: effectTabs.currentIndex === 0
                                    ? backend.controlLabels.slice(0, backend.firstEffectControl)
                                    : backend.controlLabels.slice(backend.firstEffectControl)
                                delegate: ColumnLayout {
                                    id: adjustment
                                    required property int index
                                    required property string modelData
                                    readonly property int control: index + (effectTabs.currentIndex === 0 ? 0 : backend.firstEffectControl)
                                    readonly property string label: {
                                        const language = translator.language
                                        return qsTranslate("Adjustments", modelData)
                                    }
                                    Layout.fillWidth: true
                                    spacing: 0
                                    RowLayout {
                                        Layout.fillWidth: true
                                        Label { Layout.fillWidth: true; text: adjustment.label }
                                        Label {
                                            opacity: 0.8
                                            text: {
                                                const language = translator.language
                                                const value = backend.values[adjustment.control]
                                                const locale = Qt.locale()
                                                return adjustment.control === 0
                                                    ? qsTr("%1 EV").arg((value / 100).toLocaleString(locale, 'f', 2))
                                                    : value.toLocaleString(locale, 'f', 0)
                                            }
                                        }
                                    }
                                    Slider {
                                        Layout.fillWidth: true
                                        Layout.preferredHeight: win.compact ? 18 : 26
                                        objectName: "adjustmentSlider" + adjustment.control
                                        from: backend.controlMinimum(adjustment.control)
                                        to: backend.controlMaximum(adjustment.control)
                                        stepSize: adjustment.control === 0 ? 5 : 1
                                        value: backend.values[adjustment.control]
                                        enabled: win.canEdit && !win.cropping
                                        Accessible.name: adjustment.label
                                        onMoved: {
                                            win.original = false
                                            backend.adjust(adjustment.control, value)
                                            if (!pressed)
                                                backend.finishAdjustment()
                                        }
                                        onPressedChanged: if (!pressed) backend.finishAdjustment()
                                    }
                                }
                            }
                            GridLayout {
                                columns: 2
                                rowSpacing: 2
                                Layout.fillWidth: true
                                ActionButton {
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: 38
                                    horizontalPadding: 3
                                    text: qsTr("Crop")
                                    enabled: win.canEdit && !backend.busy && !win.cropping
                                    onClicked: win.startCrop()
                                }
                                ActionButton {
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: 38
                                    horizontalPadding: 3
                                    text: qsTr("Reset")
                                    enabled: win.canEdit && !win.cropping
                                    onClicked: backend.reset()
                                }
                                ActionButton {
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: 38
                                    horizontalPadding: 3
                                    text: qsTr("Rotate left")
                                    enabled: win.canEdit && !win.cropping
                                    onClicked: win.rotatePhoto(false)
                                }
                                ActionButton {
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: 38
                                    horizontalPadding: 3
                                    text: qsTr("Rotate right")
                                    enabled: win.canEdit && !win.cropping
                                    onClicked: win.rotatePhoto(true)
                                }
                            }
                        }
                    }
                }
            }

            ListView {
                id: strip
                objectName: "filmstrip"
                Layout.fillWidth: true
                Layout.preferredHeight: 81
                visible: !win.showLibrary && win.hasSelection
                orientation: ListView.Horizontal
                spacing: 8
                clip: true
                cacheBuffer: 0
                model: backend.photoModel
                currentIndex: backend.selected
                delegate: Button {
                    id: tile
                    required property int index
                    required property string photoName
                    required property string photoPath
                    property bool initialized: false
                    property string requestedPath: ""
                    property int thumbnailRevision: 0
                    readonly property bool inViewport: visible &&
                        x < strip.contentX + strip.width && x + width > strip.contentX

                    function syncThumbnailRequest() {
                        if (!initialized)
                            return
                        const path = inViewport ? photoPath : ""
                        if (path === requestedPath)
                            return
                        if (requestedPath)
                            backend.releaseThumbnail(requestedPath)
                        requestedPath = path
                        if (requestedPath)
                            backend.requestThumbnail(requestedPath)
                    }

                    Component.onCompleted: {
                        initialized = true
                        syncThumbnailRequest()
                    }
                    Component.onDestruction: if (requestedPath && backend) backend.releaseThumbnail(requestedPath)
                    onInViewportChanged: syncThumbnailRequest()
                    onPhotoPathChanged: syncThumbnailRequest()

                    Connections {
                        target: backend
                        function onThumbnailChanged(path) {
                            if (path === tile.requestedPath)
                                ++tile.thumbnailRevision
                        }
                    }

                    width: 105
                    height: 77
                    Accessible.name: photoName
                    enabled: !win.cropping && !backend.catalogTransfer
                    onClicked: {
                        backend.select(index)
                        win.original = false
                    }
                    background: Rectangle {
                        radius: theme.radius
                        color: win.panel
                        border.color: backend.selected === tile.index ? theme.accent : win.line
                        border.width: backend.selected === tile.index ? 2 : 1
                    }
                    contentItem: ColumnLayout {
                        spacing: 2
                        Image {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 42
                            cache: false
                            source: tile.requestedPath
                                ? "image://photos/thumb/" + tile.index + "/" + tile.thumbnailRevision : ""
                            fillMode: Image.PreserveAspectCrop
                            clip: true
                        }
                        Label {
                            Layout.fillWidth: true
                            text: tile.photoName
                            textFormat: Text.PlainText
                            elide: Text.ElideMiddle
                            font.pixelSize: 11
                        }
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                visible: !!backend.catalogLoadError || !!backend.catalogSaveError
                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    textFormat: Text.PlainText
                    text: backend.catalogLoadError
                        ? qsTr("Could not open the photo catalog. %1").arg(backend.catalogLoadError)
                        : qsTr("Could not save to the photo catalog. %1").arg(backend.catalogSaveError)
                }
                ActionButton {
                    visible: !!backend.catalogSaveError
                    text: qsTr("Retry save")
                    onClicked: backend.retryCatalogSave()
                }
            }

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
                visible: !!backend.catalogTransferError
                text: qsTr("Catalog operation failed. %1").arg(backend.catalogTransferError)
            }

            RowLayout {
                Layout.fillWidth: true
                visible: backend.copyImportActive ||
                         (operationStatus.text.length > 0 && !backend.catalogTransferError &&
                          (backend.catalogTransfer || (!backend.catalogLoadError && !backend.catalogSaveError)))

                Label {
                    id: operationStatus
                    objectName: "operationStatus"
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    textFormat: Text.PlainText
                    opacity: 0.8
                    visible: text.length > 0
                    readonly property string status: [
                        "", qsTr("No new photos to import."), qsTr("Some files could not be opened."),
                        qsTr("Choose a different filename to protect the original."),
                        qsTr("Photo exported."), qsTr("Export failed. Choose a writable JPEG or PNG destination."),
                        qsTr("The selected photo changed. Open Export again."),
                        qsTr("Catalog backup saved."),
                        backend.catalogRecoveryPath
                            ? qsTr("Catalog restored. The previous catalog is in the recovery folder.")
                            : qsTr("Catalog restored."),
                        qsTr("Choose an existing writable folder for copies."),
                        qsTr("Original relinked."),
                        qsTr("A filename prefix cannot contain path separators."),
                        qsTr("Choose a readable source folder."),
                        qsTr("Using the changed file as the original.")
                    ][win.statusCode]
                    readonly property string copyStatus: win.copiedPhotos < 0 ? ""
                        : win.copyCancelled ? qsTr("Copy import cancelled. Photos added (%1).").arg(win.copiedPhotos)
                        : qsTr("Copy import complete. Photos added (%1).").arg(win.copiedPhotos)
                    text: backend.catalogTransfer ? qsTr("Working on the catalog…")
                        : win.quitWhenSaved && backend.catalogSaving ? qsTr("Saving the catalog…")
                        : backend.copyImportActive ? (backend.copyImportCancelling
                            ? qsTr("Cancelling copy import…") : qsTr("Copying photos…"))
                        : backend.busy ? qsTr("Processing photos…") : win.pickerError ||
                        [status, copyStatus,
                         win.skippedDuplicates > 0 ? qsTr("Skipped exact duplicates (%1).").arg(win.skippedDuplicates) : "",
                         win.failedCopies > 0 ? qsTr("Could not open or copy files (%1).").arg(win.failedCopies) : ""]
                            .filter(message => message.length > 0).join(" ")
                }

                ActionButton {
                    id: cancelCopy
                    objectName: "cancelCopyImport"
                    text: qsTr("Cancel copy import")
                    visible: backend.copyImportActive
                    enabled: !backend.copyImportCancelling
                    onClicked: backend.cancelCopyImport()
                }
            }
        }
    }

    component AppDialog: Dialog {
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        Overlay.modal: Rectangle { color: "#88000000" }
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: win.line
            radius: theme.radius
        }
    }

    AppDialog {
        id: help
        objectName: "help"
        title: qsTr("Keyboard shortcuts")
        implicitWidth: 370
        footer: DialogButtonBox {
            alignment: Qt.AlignRight
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true
            ActionButton { text: qsTr("Close"); onClicked: help.close() }
        }
        contentItem: ColumnLayout {
            implicitWidth: 330
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true
            Repeater {
                model: [
                    [qsTr("Library"), "Ctrl+L"],
                    [qsTr("Open the focused photo"), "Enter"], [qsTr("Back to the library"), "Esc"],
                    [qsTr("Mark a photo for review"), "Space"],
                    [qsTr("Toggle Quick Collection membership"), "B"],
                    [qsTr("Rate in the library"), "0–5"],
                    [qsTr("Pick, reject, or clear flag in the library"), "P / X / U"],
                    [qsTr("Import photos"), "Ctrl+O"], [qsTr("Export photo"), "Ctrl+S"],
                    [qsTr("Compare with original"), "Space"], [qsTr("Undo"), "Ctrl+Z"],
                    [qsTr("Redo"), "Ctrl+Shift+Z"], [qsTr("Crop"), "C"],
                    [qsTr("Apply crop"), "Enter"], [qsTr("Cancel crop"), "Esc"],
                    [qsTr("Rotate right"), "Ctrl+R"], [qsTr("Rotate left"), "Ctrl+Shift+R"],
                    [qsTr("Switch adjustment tabs"), "E"],
                    [qsTr("Quit"), "Q"], [qsTr("Keyboard shortcuts"), "?"]
                ]
                delegate: RowLayout {
                    required property var modelData
                    Label { Layout.fillWidth: true; text: parent.modelData[0] }
                    Label { text: parent.modelData[1]; color: theme.accent }
                }
            }
        }
    }

    AppDialog {
        id: importDialog
        objectName: "importSelectionDialog"
        implicitWidth: 400
        title: qsTr("Import photos")
        closePolicy: Popup.CloseOnEscape
        property var selectedUrls: []
        property var folderFiles: []
        property var excludedRows: ({})
        property string destination: ""
        readonly property bool copyMode: importMode.currentIndex === 1
        readonly property int selectionCount: folderFiles.length > 0
            ? folderFiles.length - Object.keys(excludedRows).length : selectedUrls.length

        function setIncluded(row, included) {
            const exclusions = Object.assign({}, excludedRows)
            if (included)
                delete exclusions[row]
            else
                exclusions[row] = true
            excludedRows = exclusions
        }

        onClosed: {
            selectedUrls = []
            folderFiles = []
            excludedRows = ({})
            destination = ""
            importPrefix.text = ""
            importMode.currentIndex = 0
        }
        footer: DialogButtonBox {
            alignment: Qt.AlignRight
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true
            ActionButton { text: qsTr("Cancel"); onClicked: importDialog.reject() }
            ActionButton {
                objectName: "confirmImport"
                text: qsTr("Import")
                highlighted: true
                enabled: !backend.busy && importDialog.selectionCount > 0 &&
                         (!importDialog.copyMode || (importDialog.destination.length > 0 && importPrefix.acceptableInput))
                onClicked: importDialog.accept()
            }
        }
        onAccepted: {
            const urls = folderFiles.length > 0
                ? folderFiles.filter((file, index) => !excludedRows[index]).map(file => file.url)
                : selectedUrls
            if (copyMode)
                backend.importCopies(urls, destination, importPrefix.text)
            else
                backend.importPhotos(urls)
        }
        contentItem: ColumnLayout {
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            ComboBox {
                id: importMode
                objectName: "importMode"
                Layout.fillWidth: true
                Accessible.name: qsTr("Import mode")
                model: [qsTr("Reference in place"), qsTr("Copy to folder")]
            }

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: importDialog.copyMode
                    ? qsTr("Copy %1 selected files into the chosen folder?").arg(importDialog.selectionCount)
                    : qsTr("Add %1 selected files to the catalog? The originals will stay in their current folders.")
                        .arg(importDialog.selectionCount)
            }

            ListView {
                objectName: "folderImportFiles"
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(190, contentHeight)
                visible: importDialog.folderFiles.length > 0
                clip: true
                model: importDialog.folderFiles
                ScrollBar.vertical: ScrollBar {}
                delegate: CheckBox {
                    required property var modelData
                    required property int index
                    width: ListView.view.width
                    text: modelData.name
                    checked: !importDialog.excludedRows[index]
                    onToggled: importDialog.setIncluded(index, checked)
                }
            }

            TextField {
                id: importPrefix
                objectName: "importPrefix"
                Layout.fillWidth: true
                visible: importDialog.copyMode
                placeholderText: qsTr("Filename prefix (optional)")
                Accessible.name: placeholderText
                validator: RegularExpressionValidator { regularExpression: /^[^/\\]*$/ }
            }

            ActionButton {
                objectName: "chooseImportDestination"
                visible: importDialog.copyMode
                text: qsTr("Choose a destination folder")
                onClicked: {
                    win.pickerError = ""
                    backend.chooseImportDestination()
                }
            }

            Label {
                Layout.fillWidth: true
                visible: importDialog.copyMode && importDialog.destination.length > 0
                text: importDialog.destination
                textFormat: Text.PlainText
                wrapMode: Text.WrapAnywhere
            }

            Label {
                Layout.fillWidth: true
                visible: importDialog.copyMode && win.pickerError.length > 0
                text: win.pickerError
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
            }
        }
    }

    AppDialog {
        id: restoreDialog
        objectName: "restoreCatalogDialog"
        implicitWidth: 400
        title: qsTr("Restore this catalog backup?")
        closePolicy: Popup.CloseOnEscape
        footer: DialogButtonBox {
            alignment: Qt.AlignRight
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true
            ActionButton {
                text: qsTr("Restore")
                enabled: backend.canRestoreCatalog
                onClicked: {
                    restoreDialog.close()
                    backend.restoreCatalogBackup(win.restoreSource)
                }
            }
            ActionButton { text: qsTr("Cancel"); onClicked: restoreDialog.close() }
        }
        contentItem: Label {
            wrapMode: Text.Wrap
            LayoutMirroring.enabled: win.rightToLeft
            text: qsTr("This replaces the active library and saved edits. Photo Lab keeps a copy of the previous catalog. Original photos stay in their folders.")
        }
    }

    AppDialog {
        id: catalogQuit
        implicitWidth: 380
        title: qsTr("Quit without saving catalog changes?")
        footer: DialogButtonBox {
            alignment: Qt.AlignRight
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true
            ActionButton {
                text: qsTr("Discard")
                onClicked: {
                    catalogQuit.close()
                    win.discardConfirmed = true
                    win.close()
                }
            }
            ActionButton {
                text: qsTr("Retry save")
                onClicked: {
                    catalogQuit.close()
                    win.quitWhenSaved = true
                    backend.retryCatalogSave()
                }
            }
            ActionButton { text: qsTr("Cancel"); onClicked: catalogQuit.close() }
        }
    }

    AppDialog {
        id: discard
        implicitWidth: 360
        title: qsTr("Discard unexported edits?")
        footer: DialogButtonBox {
            alignment: Qt.AlignRight
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true
            ActionButton {
                text: qsTr("Discard")
                onClicked: {
                    discard.close()
                    win.discardConfirmed = true
                    win.close()
                }
            }
            ActionButton { text: qsTr("Cancel"); onClicked: discard.close() }
        }
        contentItem: Label {
            wrapMode: Text.Wrap
            LayoutMirroring.enabled: win.rightToLeft
            text: qsTr("Your edits are kept for this session. Export any photos you want to keep before quitting.")
        }
    }
}
