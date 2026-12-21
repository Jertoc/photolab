import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The detail view's photo panel: the fitted or 1:1 photo, the empty state,
// cropping, the offline-original banner, and the photo's name and view toggles.
Rectangle {
    id: view
    property bool hasPhoto: false
    property bool hasSelection: false
    property bool canImport: false
    property bool cropping: false
    property bool original: false
    property bool actualPixels: false
    property bool wantsDetail: false
    property real pixelRatio: 1
    // Picking a neutral point (issue #13): a click on the fitted photo reports where, as fractions.
    // Picking a point of the photo: a neutral for white balance, or a color to sample.
    property bool picking: false
    // Lays the clipping overlay (issue #20) over the edited photo; never over Original, crop, or 1:1.
    property bool showClipping: false
    // The chosen mask's handles (issue #22), while the Masks tab shows one, or -1; and its overlay.
    property int maskIndex: -1
    // The mask's part whose handles show (slice 4); the overlay is the whole mask's.
    property int maskPart: 0
    property bool showMaskOverlay: false
    // A brush mask is chosen (issue #22, slice 2): dragging on the photo paints with these.
    property bool painting: false
    property real brushRadius: 0.05
    property int brushFeather: 50
    property int brushFlow: 100
    property bool brushErase: false
    // Select object's box tool (issue #23 slice 4): the box, left, top, right, bottom as fractions
    // of the photo as shown, drawn and moved on the photo in place of the mask's handles.
    property bool drawingBox: false
    property var objectBox: [0.25, 0.25, 0.75, 0.75]
    signal objectBoxMoved(var box)
    signal objectBoxConfirmed()
    // The Retouch tab shows (issue #24): the spots' circles, the chosen spot's source, and a click
    // places a spot of spotRadius.
    property bool retouching: false
    property bool retouchEditable: false
    property int spotIndex: -1
    property real spotRadius: 0.02
    // The spots show and take the pointer, fitted or at 1:1 (slice 2): not in the original, or while
    // cropping or picking, so the spot keys are off then too.
    readonly property bool retouchShown: retouchOverlay.visible || detailRetouchOverlay.visible
    // Visualize spots (issue #24, slice 2), on the Retouch tab: the photo as shown, fitted or at 1:1,
    // through the spot view (spotview.h) at spotThreshold, under the spots' circles. Not in the
    // original, or while cropping or picking; it covers the clipping overlay. Display only.
    property bool visualizeSpots: false
    property int spotThreshold: 50
    // Visualize depth (issue #25): lens blur's depth map over the fitted photo, near white, far black,
    // the depths kept sharp green. Not over Original or crop; shown while picking the focus.
    property bool showDepth: false
    // Lens blur's brush (slice 2): -1 none, 0 Focus, 1 Blur; a drag on the fitted photo paints it.
    property int depthBrush: -1
    property real depthBrushRadius: 0.05
    property int depthBrushFeather: 50
    property int depthBrushFlow: 100
    property bool depthBrushErase: false
    // Off, its image goes.
    onShowDepthChanged: if (!showDepth) backend.releaseDepthView()
    readonly property bool showsSpotView: view.retouching && view.visualizeSpots && view.hasPhoto && !view.original
                                          && !view.cropping && !view.picking
    // Off, its images go (a 24 MP one is about 96 MB).
    onShowsSpotViewChanged: if (!showsSpotView) backend.releaseSpotViews()
    // At 1:1 the view of a full-size image takes tens of milliseconds (on a worker since issue #273),
    // so the 1:1 view follows the threshold once the slider has rested, not at every step.
    property int detailSpotThreshold: 50
    Component.onCompleted: detailSpotThreshold = spotThreshold
    onSpotThresholdChanged: detailThresholdSettle.restart()
    Timer {
        id: detailThresholdSettle
        interval: 250
        onTriggered: view.detailSpotThreshold = view.spotThreshold
    }
    signal spotChosen(int index)
    signal spotPlaced(real x, real y)
    signal adjusting()
    property alias cropSelection: cropOverlay.selection
    // The crop's locked aspect, width to height after rotation; zero for a free crop (issue #17).
    property alias cropAspectWidth: cropOverlay.aspectWidth
    property alias cropAspectHeight: cropOverlay.aspectHeight
    // Free, Original, the fixed ratios, Custom; a fixed ratio's terms are its portrait form but 16:9.
    readonly property var aspectRatios: [[0, 0], [0, 0], [1, 1], [4, 5], [5, 7], [2, 3], [16, 9], [0, 0]]
    readonly property int customAspect: 7
    property int aspectChoice: 0

    function gcd(a, b) { return b ? gcd(b, a % b) : a }
    function sameRatio(w, h, a, b) { return w * b === h * a }
    // The tool's state from a stored aspect: the choice that names it, in its orientation.
    function loadCropAspect(aspect) {
        const w = aspect.width, h = aspect.height
        cropOverlay.aspectWidth = w > 0 && h > 0 ? w : 0
        cropOverlay.aspectHeight = w > 0 && h > 0 ? h : 0
        if (!(w > 0 && h > 0)) {
            view.aspectChoice = 0
            return
        }
        const photo = backend.uncroppedSize
        if (photo.width > 0 && sameRatio(w, h, photo.width, photo.height)) {
            view.aspectChoice = 1
            return
        }
        for (let i = 2; i < view.customAspect; ++i) {
            const r = view.aspectRatios[i]
            if (sameRatio(w, h, r[0], r[1]) || sameRatio(w, h, r[1], r[0])) {
                view.aspectChoice = i
                return
            }
        }
        customWidth.value = w
        customHeight.value = h
        view.aspectChoice = view.customAspect
    }
    // A lock the stored box doesn't have (a crop made before it, or a photo of another aspect)
    // reshapes the box, so Enter applies what's shown.
    function fitLoadedAspect() {
        if (!cropOverlay.hasAspect())
            cropOverlay.lockBox()
    }
    // A typed Custom term the field hasn't taken yet, as when Enter applies the crop.
    function commitCropTools() {
        let changed = false
        for (const box of [customWidth, customHeight]) {
            const typed = box.valueFromText(box.contentItem.text, box.locale)
            if (!isNaN(typed) && typed >= box.from && typed <= box.to && typed !== box.value) {
                box.value = typed
                changed = true
            }
        }
        if (changed && view.aspectChoice === view.customAspect)
            view.chooseAspect(view.customAspect)
    }
    // Lock the box to a choice: a fixed ratio in the box's own orientation, Original in the
    // photo's, Custom as typed.
    function chooseAspect(index) {
        view.aspectChoice = index
        let w = 0, h = 0
        if (index === 1) {
            const photo = backend.uncroppedSize
            const d = gcd(photo.width, photo.height)
            w = d ? photo.width / d : 0
            h = d ? photo.height / d : 0
        } else if (index === view.customAspect) {
            w = customWidth.value
            h = customHeight.value
        } else if (index > 1) {
            w = view.aspectRatios[index][0]
            h = view.aspectRatios[index][1]
            // The orientation of the lock it replaces, or of the box; a square box, within rounding,
            // is landscape.
            const box = cropOverlay.selection
            const landscape = cropOverlay.locked && cropOverlay.aspectWidth !== cropOverlay.aspectHeight
                ? cropOverlay.aspectWidth > cropOverlay.aspectHeight
                : box.width * cropOverlay.width >= 0.99 * box.height * cropOverlay.height
            if ((landscape && w < h) || (!landscape && w > h)) {
                const t = w
                w = h
                h = t
            }
        }
        cropOverlay.aspectWidth = w
        cropOverlay.aspectHeight = h
        cropOverlay.selection = view.geometryBase
        cropOverlay.lockBox()
        view.keepInside()
    }
    function swapCropAspect() {
        if (!cropOverlay.locked)
            return
        const w = cropOverlay.aspectWidth
        cropOverlay.aspectWidth = cropOverlay.aspectHeight
        cropOverlay.aspectHeight = w
        // Original turned is no longer the photo's aspect, unless the photo is square.
        const photo = backend.uncroppedSize
        if (view.aspectChoice === view.customAspect
            || (view.aspectChoice === 1 && !sameRatio(cropOverlay.aspectWidth, cropOverlay.aspectHeight,
                                                      photo.width, photo.height))) {
            customWidth.value = cropOverlay.aspectWidth
            customHeight.value = cropOverlay.aspectHeight
            view.aspectChoice = view.customAspect
        }
        cropOverlay.selection = view.geometryBase
        cropOverlay.swapBox()
        view.keepInside()
    }
    // Leaving crop hides its tools: a hidden field keeping the focus would swallow the shortcuts.
    // Starting it hides the adjustments, which may hold it too.
    onCroppingChanged: {
        if (view.cropping !== view.isInside(cropPanel, view.Window.activeFocusItem))
            view.forceActiveFocus()
        if (view.cropping)
            cropScroll.contentItem.contentY = 0
        if (!view.cropping) {
            levelTool.checked = false
            guidedTool.checked = false
            backend.clearPreviewGeometry()
        }
    }
    function isInside(ancestor, item) {
        for (let inside = item; inside; inside = inside.parent)
            if (inside === ancestor)
                return true
        return false
    }
    // Straighten, flip, and perspective being tried (issue #17): stored only when the crop is
    // applied. The box a change starts from is the last one drawn, so trying values doesn't shrink it.
    property int straighten: 0
    property bool flipHorizontal: false
    property bool flipVertical: false
    property int perspectiveVertical: 0
    property int perspectiveHorizontal: 0
    property rect geometryBase: Qt.rect(0, 0, 1, 1)
    // Guided's lines: objects with x1, y1, x2, y2 as fractions where the photo itself has them,
    // before straighten and perspective, and upright.
    property var guideLines: []
    readonly property bool warped: view.straighten !== 0 || view.perspectiveVertical !== 0
                                   || view.perspectiveHorizontal !== 0
    function geometry() {
        return { straighten: view.straighten, flipHorizontal: view.flipHorizontal,
                 flipVertical: view.flipVertical, vertical: view.perspectiveVertical,
                 horizontal: view.perspectiveHorizontal }
    }
    function loadGeometry() {
        view.straighten = backend.straighten
        view.flipHorizontal = backend.flipHorizontal
        view.flipVertical = backend.flipVertical
        view.perspectiveVertical = backend.perspectiveVertical
        view.perspectiveHorizontal = backend.perspectiveHorizontal
        view.geometryBase = cropOverlay.selection
        view.guideLines = []
        view.guidesTooClose = false
        levelTool.checked = false
        guidedTool.checked = false
    }
    function showGeometry() {
        const shown = view.geometry()
        backend.previewGeometry(shown)
        cropOverlay.selection = backend.constrainCropRect(view.geometryBase, shown,
                                                          cropOverlay.aspectWidth, cropOverlay.aspectHeight)
        cropOverlay.guideLines = view.guideLines.map(function(line) {
            const from = backend.warpPoint(Qt.point(line.x1, line.y1), shown)
            const to = backend.warpPoint(Qt.point(line.x2, line.y2), shown)
            return { x1: from.x, y1: from.y, x2: to.x, y2: to.y }
        })
    }
    function setStraighten(tenths) {
        view.straighten = Math.max(-450, Math.min(450, Math.round(tenths)))
        view.showGeometry()
    }
    function setPerspective(vertical, horizontal) {
        view.perspectiveVertical = Math.max(-100, Math.min(100, Math.round(vertical)))
        view.perspectiveHorizontal = Math.max(-100, Math.min(100, Math.round(horizontal)))
        view.showGeometry()
    }
    // Upright (issue #241): mode 0 Auto, 1 Level, 2 Vertical, 3 Full stores the straighten and
    // perspective found from the photo's lines as one undo step, and the sliders show it, mirrored
    // for a flip being tried here; the box and anything else being tried stay. Nothing changes when
    // no usable lines are found, which the status says.
    function upright(mode) {
        levelTool.checked = false
        guidedTool.checked = false
        if (!backend.autoUpright(mode))
            return
        let straighten = backend.straighten, vertical = backend.perspectiveVertical
        let horizontal = backend.perspectiveHorizontal
        if (view.flipHorizontal !== backend.flipHorizontal) {
            straighten = -straighten
            horizontal = -horizontal
        }
        if (view.flipVertical !== backend.flipVertical) {
            straighten = -straighten
            vertical = -vertical
        }
        view.straighten = straighten
        view.perspectiveVertical = vertical
        view.perspectiveHorizontal = horizontal
        view.showGeometry()
    }
    // Set when Guided's last lines couldn't tell a tilt.
    property bool guidesTooClose: false
    function solve(lines, axes) {
        const solved = backend.solveGuides(lines, view.geometry(), axes)
        view.straighten = solved.straighten
        view.perspectiveVertical = solved.vertical
        view.perspectiveHorizontal = solved.horizontal
        view.showGeometry()
        return solved
    }
    // A line drawn on screen, in the overlay's pixels, where the photo itself has it: upright when
    // it is nearer upright than level on screen. Null when its ends map to no point of the photo's
    // plane, which a tilt within its range never makes on the canvas.
    function lineOnPhoto(from, to) {
        const w = cropOverlay.width, h = cropOverlay.height
        const shown = view.geometry()
        const start = backend.unwarpPoint(Qt.point(from.x / w, from.y / h), shown)
        const end = backend.unwarpPoint(Qt.point(to.x / w, to.y / h), shown)
        if (start === undefined || start === null || end === undefined || end === null)
            return null
        return { x1: start.x, y1: start.y, x2: end.x, y2: end.y,
                 upright: Math.abs(to.y - from.y) > Math.abs(to.x - from.x) }
    }
    function lineDrawn(from, to) {
        const line = view.lineOnPhoto(from, to)
        if (levelTool.checked) {
            // Level: the straighten that makes this one line level or upright.
            levelTool.checked = false
            if (line)
                view.solve([line], { straighten: true })
            return
        }
        if (!line)
            return
        // Guided: up to two upright and two level lines, a third replacing the older of its kind.
        // Two of a kind solve that axis's perspective; any line solves the straighten.
        let lines = view.guideLines.slice()
        if (lines.filter(function(l) { return l.upright === line.upright }).length >= 2)
            lines.splice(lines.findIndex(function(l) { return l.upright === line.upright }), 1)
        lines.push(line)
        view.guideLines = lines
        const upright = lines.filter(function(l) { return l.upright }).length
        view.guidesTooClose = view.solve(lines, { straighten: true, vertical: upright >= 2,
                                                  horizontal: lines.length - upright >= 2 }).tiltRefused
    }
    function clearGuides() {
        view.guideLines = []
        cropOverlay.guideLines = []
        view.guidesTooClose = false
    }
    // Mirrors what's shown: the box and Guided's lines mirror with it, and the angle and the
    // perspective across the flip change sign.
    function flip(horizontal) {
        const box = cropOverlay.selection, base = view.geometryBase
        if (horizontal) {
            view.flipHorizontal = !view.flipHorizontal
            cropOverlay.selection = Qt.rect(1 - box.x - box.width, box.y, box.width, box.height)
            view.geometryBase = Qt.rect(1 - base.x - base.width, base.y, base.width, base.height)
            view.perspectiveHorizontal = -view.perspectiveHorizontal
        } else {
            view.flipVertical = !view.flipVertical
            cropOverlay.selection = Qt.rect(box.x, 1 - box.y - box.height, box.width, box.height)
            view.geometryBase = Qt.rect(base.x, 1 - base.y - base.height, base.width, base.height)
            view.perspectiveVertical = -view.perspectiveVertical
        }
        view.guideLines = view.guideLines.map(function(l) {
            return horizontal ? { x1: 1 - l.x1, y1: l.y1, x2: 1 - l.x2, y2: l.y2, upright: l.upright }
                              : { x1: l.x1, y1: 1 - l.y1, x2: l.x2, y2: 1 - l.y2, upright: l.upright }
        })
        view.straighten = -view.straighten
        view.showGeometry()
    }
    // An aspect change reshapes the box drawn, before the warp shrank it, so trying ratios in turn
    // doesn't shrink it step by step; what's shown is that box kept inside the photo.
    function keepInside() {
        view.geometryBase = cropOverlay.selection
        if (view.warped)
            cropOverlay.selection = backend.constrainCropRect(view.geometryBase, view.geometry(),
                                                              cropOverlay.aspectWidth, cropOverlay.aspectHeight)
    }
    function cycleCropGuide() { cropOverlay.guide = (cropOverlay.guide + 1) % cropOverlay.guideCount }
    function clearCrop() {
        view.aspectChoice = 0
        cropOverlay.aspectWidth = 0
        cropOverlay.aspectHeight = 0
        cropOverlay.selection = Qt.rect(0, 0, 1, 1)
        view.keepInside()
    }
    // The pane beside the edited photo (issue #16): before/after or the pinned reference. Off while
    // cropping and at 1:1, so crop, picking, and the detail view keep to the edited photo.
    readonly property bool split: backend.sideView !== 0 && backend.sideShown && view.hasPhoto && !view.cropping
                                  && !view.wantsDetail

    signal importPhotos()
    signal applyCrop()
    signal cancelCrop()
    signal toggleActualPixels()
    signal toggleOriginal()
    signal picked(real x, real y)

    radius: theme.radii.control
    border.color: theme.border.subtle
    color: theme.surface.canvas

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 16
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 14

            Item {
                id: photoArea
                Layout.fillWidth: true
                Layout.fillHeight: true
                // Side by side, stacked when the area is taller than wide; the side pane comes first.
                readonly property bool stacked: height > width
                readonly property real gap: 8
                readonly property real paneWidth: view.split && !stacked ? (width - gap) / 2 : width
                readonly property real paneHeight: view.split && stacked ? (height - gap) / 2 : height
                readonly property bool sideFirst: view.split

                Item {
                    id: sidePane
                    objectName: "sidePane"
                    visible: view.split
                    x: photoArea.stacked || photoArea.sideFirst ? 0 : photoArea.paneWidth + photoArea.gap
                    y: 0
                    width: photoArea.paneWidth
                    height: photoArea.paneHeight
                    Image {
                        id: sidePhoto
                        objectName: "sidePhoto"
                        anchors.fill: parent
                        Accessible.role: Accessible.Graphic
                        Accessible.name: backend.sideLabel
                        fillMode: Image.PreserveAspectFit
                        cache: false
                        source: view.split ? "image://photos/side/" + backend.sideRevision : ""
                    }
                    BusyIndicator {
                        anchors.centerIn: parent
                        running: view.split && backend.sideLoading
                        visible: running
                    }
                    PaneLabel {
                        objectName: "sideLabel"
                        text: backend.sideLabel
                    }
                }

                PaneLabel {
                    objectName: "editLabel"
                    visible: view.split
                    maximumWidth: preview.width - 12
                    x: preview.x + 6
                    y: preview.y + 6
                    z: 2
                    text: view.original ? qsTr("Original") : qsTr("Edit")
                }

                Image {
                    id: preview
                    objectName: "fittedPhoto"
                    x: !view.split ? 0 : photoArea.stacked ? 0 : photoArea.sideFirst ? photoArea.paneWidth + photoArea.gap : 0
                    y: view.split && photoArea.stacked ? photoArea.paneHeight + photoArea.gap : 0
                    width: photoArea.paneWidth
                    height: photoArea.paneHeight
                    // Rendered off the UI thread (issue #244): shown once a render of the photo is ready.
                    readonly property bool rendered: (view.hasPhoto || backend.offlinePreviewReady) &&
                        (backend.revision, backend.previewReady)
                    visible: rendered && !detailViewport.visible
                    fillMode: Image.PreserveAspectFit
                    cache: false
                    source: rendered
                        ? "image://photos/" + (view.hasPhoto && view.original ? "original/" + backend.selected + "/" + backend.revision
                        : view.hasPhoto && view.cropping ? "crop/" + backend.revision + "-" + backend.cropRevision
                        : "edit/" + backend.revision) : ""
                }

                Image {
                    id: clippingOverlay
                    objectName: "clippingOverlay"
                    x: preview.x
                    y: preview.y
                    width: preview.width
                    height: preview.height
                    fillMode: Image.PreserveAspectFit
                    // Each pixel of the overlay is a pixel of the preview, so it stays crisp.
                    smooth: false
                    cache: false
                    // Hidden while picking a point, so the marks don't cover what is picked.
                    visible: view.showClipping && view.hasPhoto && !view.original && !view.cropping && !view.picking
                             && preview.visible
                    source: visible ? "image://photos/clipping/" + backend.revision : ""
                }

                Image {
                    id: spotView
                    objectName: "spotView"
                    x: preview.x
                    y: preview.y
                    width: preview.width
                    height: preview.height
                    fillMode: Image.PreserveAspectFit
                    smooth: false
                    cache: false
                    visible: view.showsSpotView && preview.visible
                    source: visible ? "image://photos/spots/" + view.spotThreshold + "/" + backend.revision : ""
                }

                Image {
                    id: depthViewImage
                    objectName: "depthViewImage"
                    x: preview.x
                    y: preview.y
                    width: preview.width
                    height: preview.height
                    fillMode: Image.PreserveAspectFit
                    cache: false
                    visible: view.showDepth && view.hasPhoto && !view.original && !view.cropping && preview.visible
                    source: visible ? "image://photos/depth/" + backend.revision : ""
                }

                // The chosen mask's weight in red (issue #22), and its handles: over the edited photo
                // as painted, never over Original, crop, 1:1, or while picking a point.
                readonly property bool showsMask: view.maskIndex >= 0 && view.hasPhoto && !view.original && !view.cropping
                                                  && !view.picking && preview.visible
                                                  && preview.status === Image.Ready
                Image {
                    id: maskOverlayImage
                    objectName: "maskOverlayImage"
                    x: preview.x
                    y: preview.y
                    width: preview.width
                    height: preview.height
                    fillMode: Image.PreserveAspectFit
                    cache: false
                    visible: photoArea.showsMask && view.showMaskOverlay
                    // A range mask's overlay is made on a worker (issue #273): asked for again when ready.
                    source: visible ? "image://photos/mask/" + view.maskIndex + "/" + backend.revision
                                      + "/" + backend.overlayRevision : ""
                }
                MaskOverlay {
                    id: maskHandles
                    objectName: "maskHandles"
                    x: preview.x + (preview.width - preview.paintedWidth) / 2
                    y: preview.y + (preview.height - preview.paintedHeight) / 2
                    width: preview.paintedWidth
                    height: preview.paintedHeight
                    z: 1
                    visible: photoArea.showsMask && !view.drawingBox
                    maskIndex: visible ? view.maskIndex : -1
                    maskPart: view.maskPart
                    painting: view.painting
                    brushRadius: view.brushRadius
                    brushFeather: view.brushFeather
                    brushFlow: view.brushFlow
                    brushErase: view.brushErase
                    onAdjusting: view.adjusting()
                }
                ObjectBoxOverlay {
                    objectName: "objectBoxOverlay"
                    x: preview.x + (preview.width - preview.paintedWidth) / 2
                    y: preview.y + (preview.height - preview.paintedHeight) / 2
                    width: preview.paintedWidth
                    height: preview.paintedHeight
                    z: 1
                    visible: view.drawingBox && view.hasPhoto && !view.original && !view.cropping && !view.picking
                             && preview.visible && preview.status === Image.Ready
                    box: view.objectBox
                    onMoved: function(box) { view.objectBoxMoved(box) }
                    onConfirmed: view.objectBoxConfirmed()
                }
                // Heal and clone spots (issue #24), over the edited photo as painted, as the mask's handles.
                RetouchOverlay {
                    id: retouchOverlay
                    objectName: "retouchOverlay"
                    x: preview.x + (preview.width - preview.paintedWidth) / 2
                    y: preview.y + (preview.height - preview.paintedHeight) / 2
                    width: preview.paintedWidth
                    height: preview.paintedHeight
                    z: 1
                    visible: view.retouching && view.hasPhoto && !view.original && !view.cropping && !view.picking
                             && preview.visible && preview.status === Image.Ready
                    editable: view.retouchEditable
                    chosen: view.spotIndex
                    spotRadius: view.spotRadius
                    onAdjusting: view.adjusting()
                    onChoose: function(index) { view.spotChosen(index) }
                    onPlace: function(x, y) { view.spotPlaced(x, y) }
                }

                DepthBrushOverlay {
                    objectName: "depthBrushOverlay"
                    x: preview.x + (preview.width - preview.paintedWidth) / 2
                    y: preview.y + (preview.height - preview.paintedHeight) / 2
                    width: preview.paintedWidth
                    height: preview.paintedHeight
                    z: 1
                    visible: view.depthBrush >= 0 && view.hasPhoto && !view.original && !view.cropping && !view.picking
                             && preview.visible && preview.status === Image.Ready
                    brush: view.depthBrush
                    brushRadius: view.depthBrushRadius
                    brushFeather: view.depthBrushFeather
                    brushFlow: view.depthBrushFlow
                    brushErase: view.depthBrushErase
                    onAdjusting: view.adjusting()
                }

                MouseArea {
                    id: neutralPicker
                    objectName: "neutralPicker"
                    // Over the photo as painted, so the fractions are of the photo, not its margins.
                    x: preview.x + (preview.width - preview.paintedWidth) / 2
                    y: preview.y + (preview.height - preview.paintedHeight) / 2
                    width: preview.paintedWidth
                    height: preview.paintedHeight
                    z: 1
                    // Only over the edited photo: the original view is uncropped and unrotated.
                    visible: view.picking && !view.original && preview.visible && preview.status === Image.Ready
                    cursorShape: Qt.CrossCursor
                    onClicked: function(mouse) {
                        if (width > 0 && height > 0)
                            view.picked(mouse.x / width, mouse.y / height)
                    }
                }

                Flickable {
                    id: detailViewport
                    objectName: "detailViewport"
                    anchors.fill: parent
                    visible: view.wantsDetail && backend.detailReady
                    clip: true
                    boundsBehavior: Flickable.StopAtBounds
                    contentWidth: Math.max(width, detailPhoto.width)
                    contentHeight: Math.max(height, detailPhoto.height)
                    ScrollBar.horizontal: ScrollBar { id: detailHorizontalBar; objectName: "detailHorizontalBar" }
                    ScrollBar.vertical: ScrollBar { id: detailVerticalBar; objectName: "detailVerticalBar" }

                    onVisibleChanged: if (visible) Qt.callLater(centerPhoto)
                    // Centered as the image's size takes effect, before a frame shows it: a deferred
                    // call alone could let one frame show the photo's corner (issue #244).
                    onContentWidthChanged: centerNewSize()
                    onContentHeightChanged: centerNewSize()

                    // Centered when it shows and when its size changes; an edit that keeps the size
                    // keeps the place (slice 2 keeps the last image shown while the next develops).
                    property size centeredSize
                    function centerPhoto() {
                        if (!visible)
                            return
                        centeredSize = Qt.size(detailPhoto.width, detailPhoto.height)
                        contentX = (contentWidth - width) / 2
                        contentY = (contentHeight - height) / 2
                    }
                    function centerNewSize() {
                        if (detailPhoto.status === Image.Ready && (detailPhoto.width !== centeredSize.width
                                                                   || detailPhoto.height !== centeredSize.height))
                            centerPhoto()
                    }
                    function panBy(dx, dy) {
                        contentX = Math.max(0, Math.min(contentWidth - width, contentX - dx))
                        contentY = Math.max(0, Math.min(contentHeight - height, contentY - dy))
                    }

                    Image {
                        id: detailPhoto
                        objectName: "detailPhoto"
                        x: (detailViewport.contentWidth - width) / 2
                        y: (detailViewport.contentHeight - height) / 2
                        width: implicitWidth / view.pixelRatio
                        height: implicitHeight / view.pixelRatio
                        cache: false
                        source: detailViewport.visible
                            ? "image://photos/detail/" + backend.detailRevision + "/" + view.original : ""
                        onStatusChanged: detailViewport.centerNewSize()
                    }
                    Image {
                        id: detailSpotView
                        objectName: "detailSpotView"
                        x: detailPhoto.x
                        y: detailPhoto.y
                        width: detailPhoto.width
                        height: detailPhoto.height
                        smooth: false
                        cache: false
                        visible: view.showsSpotView && detailPhoto.status === Image.Ready
                        // Made on a worker (issue #273): asked for again when ready.
                        source: visible ? "image://photos/detailspots/" + view.detailSpotThreshold + "/" + backend.detailRevision
                                          + "/" + backend.overlayRevision : ""
                    }
                }
                // The spots at 1:1 (slice 2): over the viewport but its scroll bars, the photo where
                // the pan has it; a drag that isn't on a handle pans.
                RetouchOverlay {
                    id: detailRetouchOverlay
                    objectName: "detailRetouchOverlay"
                    x: detailViewport.x
                    y: detailViewport.y
                    width: detailViewport.width - (detailVerticalBar.visible && detailVerticalBar.size < 1 ? detailVerticalBar.width : 0)
                    height: detailViewport.height - (detailHorizontalBar.visible && detailHorizontalBar.size < 1 ? detailHorizontalBar.height : 0)
                    clip: true
                    z: 1
                    visible: view.retouching && view.hasPhoto && !view.original && !view.cropping && !view.picking
                             && detailViewport.visible && detailPhoto.status === Image.Ready
                    photoRect: Qt.rect(detailPhoto.x - detailViewport.contentX, detailPhoto.y - detailViewport.contentY,
                                       detailPhoto.width, detailPhoto.height)
                    editable: view.retouchEditable
                    chosen: view.spotIndex
                    spotRadius: view.spotRadius
                    onAdjusting: view.adjusting()
                    onChoose: function(index) { view.spotChosen(index) }
                    onPlace: function(x, y) { view.spotPlaced(x, y) }
                    onPan: function(dx, dy) { detailViewport.panBy(dx, dy) }
                }
                // A newer 1:1 image is developing while the last one shows (after an edit that keeps
                // its frame; one that changes it clears the view).
                BusyIndicator {
                    objectName: "detailDeveloping"
                    x: detailViewport.x + 8
                    y: detailViewport.y + 8
                    width: 24
                    height: 24
                    z: 2
                    opacity: 0.7
                    running: detailViewport.visible && backend.detailDeveloping
                    visible: running
                }

                ColumnLayout {
                    anchors.centerIn: parent
                    width: Math.min(320, parent.width)
                    visible: !view.hasSelection && !backend.busy && !backend.catalogLoadError
                    spacing: 12
                    Label {
                        Layout.fillWidth: true
                        text: qsTr("Open a photo to start editing")
                        font.pixelSize: theme.fontSize.heading
                        wrapMode: Text.Wrap
                        horizontalAlignment: Text.AlignHCenter
                    }
                    Label {
                        Layout.fillWidth: true
                        text: qsTr("Drop photos here or choose files to import.")
                        color: theme.text.secondary
                        wrapMode: Text.Wrap
                        horizontalAlignment: Text.AlignHCenter
                    }
                    ActionButton {
                        Layout.alignment: Qt.AlignHCenter
                        text: qsTr("Import photos")
                        highlighted: true
                        enabled: !backend.busy
                        onClicked: view.importPhotos()
                    }
                }

                ColumnLayout {
                    anchors.centerIn: parent
                    width: Math.min(380, parent.width)
                    visible: view.hasSelection && !view.hasPhoto && !backend.sourceMissing
                    Label {
                        Layout.fillWidth: true
                        text: qsTr("Loading the photo…")
                        wrapMode: Text.Wrap
                        horizontalAlignment: Text.AlignHCenter
                    }

                }

                DropArea {
                    anchors.fill: parent
                    enabled: view.canImport
                    onDropped: function(drop) {
                        if (drop.hasUrls) {
                            backend.importPhotos(drop.urls)
                            drop.acceptProposedAction()
                        }
                    }
                    Rectangle {
                        anchors.fill: parent
                        visible: parent.containsDrag
                        color: theme.surface.clear
                        border.color: theme.focus.ring
                        border.width: theme.focus.width
                        radius: theme.radii.control
                    }
                }
                CropOverlay {
                    id: cropOverlay
                    objectName: "cropOverlay"
                    anchors.centerIn: preview
                    width: preview.paintedWidth
                    height: preview.paintedHeight
                    visible: view.cropping
                    fits: function(box) { return !view.warped || backend.cropFits(box, view.geometry()) }
                    drawingLines: levelTool.checked || guidedTool.checked
                    onLineDrawn: function(from, to) { view.lineDrawn(from, to) }
                    onEdited: view.geometryBase = cropOverlay.selection
                }
            }

            // The crop tools (issue #173), beside the photo where the adjustments are otherwise, so a
            // short window keeps the photo tall: the hint, the tools scrolling, and the actions below.
            ColumnLayout {
                id: cropPanel
                objectName: "cropPanel"
                visible: view.cropping
                Layout.preferredWidth: view.width < 780 ? 225 : 272
                Layout.maximumWidth: Layout.preferredWidth
                Layout.fillHeight: true
                spacing: 10

                Label {
                    objectName: "cropHint"
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: levelTool.checked ? qsTr("Draw along a line that should be level or upright.")
                        : guidedTool.checked && view.guidesTooClose
                            ? qsTr("Those lines are too close together to set the perspective. Draw along edges further apart.")
                        : guidedTool.checked ? qsTr("Draw along two lines that should be upright, and two that should be level if you like.")
                        : qsTr("Drag on the photo to draw the area to keep. Drag its corners or edges to resize it, or inside it to move it.")
                }

                ScrollView {
                    id: cropScroll
                    objectName: "cropScroll"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    contentWidth: availableWidth
                    clip: true
                    // Shown whenever the tools run past the column, so the ones below are known to be there.
                    ScrollBar.vertical: ScrollBar {
                        objectName: "cropScrollBar"
                        parent: cropScroll
                        x: cropScroll.width - width
                        y: cropScroll.topPadding
                        height: cropScroll.availableHeight
                        policy: cropScroll.contentHeight > cropScroll.availableHeight ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
                    }
                    // The tools fit the column's width: nothing to scroll across.
                    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                    readonly property real barWidth: ScrollBar.vertical.policy === ScrollBar.AlwaysOn ? ScrollBar.vertical.width + 4 : 0

                    // Keeps the control the keyboard reached in sight, with its caption: a click needs
                    // no scrolling, since what was clicked is already in sight.
                    function reveal(focused) {
                        // The control the focus is in: a field's text takes it inside a SpinBox.
                        let item = focused
                        while (item && item !== cropTools && item.focusReason === undefined)
                            item = item.parent
                        if (!item || !view.cropping || !view.isInside(cropTools, item)
                            || (item.focusReason !== Qt.TabFocusReason && item.focusReason !== Qt.BacktabFocusReason))
                            return
                        const flick = cropScroll.contentItem
                        const top = (item.caption ?? item).mapToItem(cropTools, 0, 0).y
                        const bottom = item.mapToItem(cropTools, 0, item.height).y
                        if (top < flick.contentY)
                            flick.contentY = top
                        else if (bottom > flick.contentY + flick.height)
                            flick.contentY = Math.min(bottom - flick.height, flick.contentHeight - flick.height)
                    }
                    Connections {
                        target: view.Window.window
                        function onActiveFocusItemChanged() { cropScroll.reveal(view.Window.activeFocusItem) }
                    }

                    ColumnLayout {
                        id: cropTools
                        objectName: "cropTools"
                        x: 0
                        width: cropScroll.availableWidth - cropScroll.barWidth
                        spacing: 6

                        RowLayout {
                            id: straightenSliderCaption
                            Layout.fillWidth: true
                            Layout.topMargin: 4
                            Label { Layout.fillWidth: true; text: qsTr("Straighten"); elide: Text.ElideRight }
                            Label {
                                objectName: "straightenValue"
                                text: qsTr("%1°").arg((view.straighten / 10).toLocaleString(Qt.locale(), "f", 1))
                            }
                        }
                        AppSlider {
                            id: straightenSlider
                            readonly property Item caption: straightenSliderCaption
                            objectName: "straightenSlider"
                            Layout.fillWidth: true
                            from: -45
                            to: 45
                            stepSize: 0.1
                            value: view.straighten / 10
                            Accessible.name: qsTr("Straighten angle")
                            onMoved: view.setStraighten(value * 10)
                        }
                        RowLayout {
                            id: verticalSliderCaption
                            Layout.fillWidth: true
                            Layout.topMargin: 4
                            Label { Layout.fillWidth: true; text: qsTr("Vertical"); elide: Text.ElideRight }
                            Label {
                                objectName: "perspectiveVerticalValue"
                                text: view.perspectiveVertical.toLocaleString(Qt.locale(), "f", 0)
                            }
                        }
                        AppSlider {
                            id: verticalSlider
                            readonly property Item caption: verticalSliderCaption
                            objectName: "perspectiveVerticalSlider"
                            Layout.fillWidth: true
                            from: -100
                            to: 100
                            stepSize: 1
                            value: view.perspectiveVertical
                            Accessible.name: qsTr("Vertical perspective")
                            onMoved: view.setPerspective(value, view.perspectiveHorizontal)
                        }
                        RowLayout {
                            id: horizontalSliderCaption
                            Layout.fillWidth: true
                            Layout.topMargin: 4
                            Label { Layout.fillWidth: true; text: qsTr("Horizontal"); elide: Text.ElideRight }
                            Label {
                                objectName: "perspectiveHorizontalValue"
                                text: view.perspectiveHorizontal.toLocaleString(Qt.locale(), "f", 0)
                            }
                        }
                        AppSlider {
                            id: horizontalSlider
                            readonly property Item caption: horizontalSliderCaption
                            objectName: "perspectiveHorizontalSlider"
                            Layout.fillWidth: true
                            from: -100
                            to: 100
                            stepSize: 1
                            value: view.perspectiveHorizontal
                            Accessible.name: qsTr("Horizontal perspective")
                            onMoved: view.setPerspective(view.perspectiveVertical, value)
                        }

                        // Upright (issue #241): the sliders above, found from the photo's lines.
                        Label {
                            Layout.fillWidth: true
                            Layout.topMargin: 4
                            text: qsTr("Upright")
                            elide: Text.ElideRight
                        }
                        Flow {
                            objectName: "uprightModes"
                            Layout.fillWidth: true
                            spacing: 6
                            Repeater {
                                model: [
                                    { name: "uprightAuto", text: qsTr("Auto"),
                                      description: qsTr("Levels the photo and corrects its perspective, in balance, from the lines it finds.") },
                                    { name: "uprightLevel", text: qsTr("Level"),
                                      description: qsTr("Straightens the photo so the level lines it finds are level.") },
                                    { name: "uprightVertical", text: qsTr("Vertical"),
                                      description: qsTr("Straightens the photo and corrects its vertical perspective so the upright lines it finds are upright.") },
                                    { name: "uprightFull", text: qsTr("Full"),
                                      description: qsTr("Straightens the photo and corrects both perspectives so the lines it finds are upright and level.") }
                                ]
                                delegate: ActionButton {
                                    required property var modelData
                                    required property int index
                                    objectName: modelData.name
                                    width: Math.min(implicitWidth, parent.width)
                                    wrapMode: Text.Wrap
                                    text: modelData.text
                                    Accessible.name: qsTr("Upright: %1").arg(modelData.text)
                                    Accessible.description: modelData.description
                                    onClicked: view.upright(index)
                                }
                            }
                        }

                        Item { Layout.preferredHeight: 4 }
                        AppComboBox {
                            id: aspectBox
                            objectName: "cropAspect"
                            model: [qsTr("Free"), qsTr("Original"), "1:1", "4:5", "5:7", "2:3", "16:9", qsTr("Custom")]
                            Layout.fillWidth: true
                            currentIndex: view.aspectChoice
                            implicitContentWidthPolicy: ComboBox.WidestText
                            onActivated: function(index) { view.chooseAspect(index) }
                            Accessible.name: qsTr("Aspect ratio")
                        }
                        // One a row: beside each other their buttons leave a number no room.
                        ColumnLayout {
                            Layout.fillWidth: true
                            visible: view.aspectChoice === view.customAspect
                            AppSpinBox {
                                id: customWidth
                                objectName: "cropCustomWidth"
                                Layout.fillWidth: true
                                from: 1
                                to: 100000
                                value: 3
                                editable: true
                                Accessible.name: qsTr("Aspect width")
                                onValueModified: view.chooseAspect(view.customAspect)
                            }
                            AppSpinBox {
                                id: customHeight
                                objectName: "cropCustomHeight"
                                Layout.fillWidth: true
                                from: 1
                                to: 100000
                                value: 2
                                editable: true
                                Accessible.name: qsTr("Aspect height")
                                onValueModified: view.chooseAspect(view.customAspect)
                            }
                        }
                        ActionButton {
                            objectName: "cropSwap"
                            wrapMode: Text.Wrap
                            Layout.fillWidth: true
                            text: qsTr("Swap orientation")
                            enabled: cropOverlay.locked && cropOverlay.aspectWidth !== cropOverlay.aspectHeight
                            onClicked: view.swapCropAspect()
                        }
                        ActionButton {
                            objectName: "cropClear"
                            wrapMode: Text.Wrap
                            Layout.fillWidth: true
                            text: qsTr("Clear crop")
                            onClicked: view.clearCrop()
                        }

                        Flow {
                            Layout.fillWidth: true
                            Layout.topMargin: 4
                            spacing: 6
                            ActionButton {
                                id: levelTool
                                objectName: "levelTool"
                                width: Math.min(implicitWidth, parent.width)
                                wrapMode: Text.Wrap
                                text: qsTr("Level")
                                checkable: true
                                Accessible.description: qsTr("Draw along a line that should be level or upright.")
                                onCheckedChanged: if (checked) guidedTool.checked = false
                            }
                            ActionButton {
                                id: guidedTool
                                objectName: "guidedTool"
                                width: Math.min(implicitWidth, parent.width)
                                wrapMode: Text.Wrap
                                text: qsTr("Guided")
                                checkable: true
                                Accessible.description: qsTr("Draw along two lines that should be upright, and two that should be level if you like.")
                                onCheckedChanged: {
                                    if (checked)
                                        levelTool.checked = false
                                    else
                                        view.clearGuides()
                                }
                            }
                            ActionButton {
                                objectName: "flipHorizontal"
                                width: Math.min(implicitWidth, parent.width)
                                wrapMode: Text.Wrap
                                text: qsTr("Flip horizontal")
                                onClicked: view.flip(true)
                            }
                            ActionButton {
                                objectName: "flipVertical"
                                width: Math.min(implicitWidth, parent.width)
                                wrapMode: Text.Wrap
                                text: qsTr("Flip vertical")
                                onClicked: view.flip(false)
                            }
                        }
                        // A row of its own: a Flow right to left keeps a button where it was when its
                        // label, cycled, grows.
                        ActionButton {
                            objectName: "cropGuide"
                            Layout.fillWidth: true
                            wrapMode: Text.Wrap
                            text: [qsTr("Guide: thirds"), qsTr("Guide: grid"), qsTr("Guide: diagonals"),
                                   qsTr("Guide: golden ratio")][cropOverlay.guide]
                            onClicked: view.cycleCropGuide()
                        }
                    }
                }

                // Wrapping where the words are long rather than widening the column.
                Flow {
                    objectName: "cropActions"
                    Layout.fillWidth: true
                    spacing: 6
                    ActionButton {
                        objectName: "cropCancel"
                        width: Math.min(implicitWidth, parent.width)
                        wrapMode: Text.Wrap
                        text: qsTr("Cancel")
                        onClicked: view.cancelCrop()
                    }
                    ActionButton {
                        objectName: "cropApply"
                        width: Math.min(implicitWidth, parent.width)
                        wrapMode: Text.Wrap
                        text: qsTr("Apply crop")
                        highlighted: true
                        enabled: cropOverlay.selection.width > 0 && cropOverlay.selection.height > 0
                        onClicked: view.applyCrop()
                    }
                }
            }
        }

        Label {
            Layout.fillWidth: true
            visible: view.wantsDetail && !backend.detailReady
            wrapMode: Text.Wrap
            text: backend.detailFailed ? qsTr("Full-resolution view unavailable.")
                                        : qsTr("Loading the photo…")
        }

        SourceBanner { Layout.fillWidth: true }

        // The photo's camera profile can't be used (issue #144). The name comes from the profile or
        // the recipe, so it is shown as plain text.
        Label {
            objectName: "cameraProfileNotice"
            Layout.fillWidth: true
            visible: backend.cameraProfileMissing || backend.cameraProfileFailed
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            text: backend.cameraProfileMissing
                ? qsTr("The camera profile “%1” is missing, so this photo shows in the built-in camera color and can't be exported. Add the profile again, or choose another.").arg(backend.cameraProfileName)
                : qsTr("Photo Lab couldn't develop this photo through the camera profile “%1”, so it shows in the built-in camera color.").arg(backend.cameraProfileName)
        }

        // The photo's look isn't in the store (issue #144, slice 4).
        Label {
            objectName: "lookNotice"
            Layout.fillWidth: true
            visible: backend.lookMissing
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            text: qsTr("The look “%1” is missing, so this photo shows without it and can't be exported. Add the look again, or choose another.").arg(backend.lookName)
        }

        RowLayout {
            visible: view.hasSelection && !view.cropping
            Layout.fillWidth: true
            Label {
                Layout.fillWidth: true
                text: backend.name
                textFormat: Text.PlainText
                elide: Text.ElideMiddle
                font.weight: theme.fontWeight.strong
            }
            Label {
                color: theme.text.secondary
                visible: parent.width > 365
                text: {
                    return qsTr("%1 × %2").arg(backend.dimensions.width.toLocaleString(Qt.locale(), 'f', 0))
                                           .arg(backend.dimensions.height.toLocaleString(Qt.locale(), 'f', 0))
                }
            }
            ActionButton {
                objectName: "detailZoom"
                enabled: view.hasPhoto
                text: view.actualPixels ? qsTr("Fit") : qsTr("1:1")
                Accessible.name: view.actualPixels ? qsTr("Fit photo to view") : qsTr("Show actual pixels")
                onClicked: view.toggleActualPixels()
            }
            ActionButton {
                objectName: "compare"
                enabled: view.hasPhoto
                text: view.original ? qsTr("Show edit") : qsTr("Show original")
                onClicked: view.toggleOriginal()
            }
        }

        // The side pane's buttons (issue #16), on their own row that wraps, so the photo's row keeps
        // its width beside the adjustment panel in a narrow window.
        Flow {
            objectName: "sidePaneButtons"
            visible: view.hasSelection && !view.cropping
            Layout.fillWidth: true
            spacing: 6
            ActionButton {
                objectName: "beforeAfter"
                enabled: view.hasPhoto
                highlighted: backend.sideView === 1
                text: qsTr("Before/after")
                Accessible.name: backend.sideView === 1 ? qsTr("Hide before and after") : qsTr("Show before and after side by side")
                onClicked: backend.toggleSideView(1)
            }
            ActionButton {
                objectName: "referenceView"
                enabled: view.hasPhoto && backend.referenceKey !== "" && backend.referenceKey !== backend.photoKey
                highlighted: backend.sideView === 2
                text: qsTr("Reference")
                Accessible.name: backend.sideView === 2 ? qsTr("Hide the reference photo") : qsTr("Show the reference photo beside")
                onClicked: backend.toggleSideView(2)
            }
            ActionButton {
                objectName: "pinReference"
                enabled: view.hasPhoto
                text: backend.referenceKey !== "" && backend.referenceKey === backend.photoKey
                      ? qsTr("Unpin reference") : qsTr("Pin as reference")
                Accessible.description: qsTr("Keeps this photo beside the others you edit, for matching")
                onClicked: backend.pinReference()
            }
        }
    }
}
