import QtQuick

// The crop box over the uncropped photo (issue #17). The selection is fractions of the photo after
// rotation. Drag a corner or an edge to resize, inside to move, and elsewhere to draw a new box; a
// box covering the whole photo has nothing to move, so a drag inside it, away from its handles,
// draws. A locked aspect, width to height, holds through every gesture.
Item {
    id: overlay
    property rect selection: Qt.rect(0, 0, 1, 1)
    property int aspectWidth: 0
    property int aspectHeight: 0
    // 0 thirds, 1 grid, 2 diagonals, 3 golden ratio.
    property int guide: 0
    readonly property int guideCount: 4
    readonly property bool locked: aspectWidth > 0 && aspectHeight > 0
    readonly property real ratio: locked ? aspectWidth / aspectHeight : 0
    readonly property real handleSize: 14
    readonly property real minimum: 3
    // Straighten and perspective (issue #17): whether a box, as fractions, lies inside the warped
    // photo; a gesture stops where the next box wouldn't. Null when anything fits.
    property var fits: null
    // Level and Guided: a drag draws a line instead, and lineDrawn reports its ends in the
    // overlay's pixels.
    property bool drawingLines: false
    signal lineDrawn(point from, point to)
    // Guided's lines, shown: objects with x1, y1, x2, y2 as fractions.
    property var guideLines: []
    // A gesture finished and moved the box.
    signal edited()
    property point lineStart
    property point lineEnd
    property bool drawingLine: false

    Accessible.role: Accessible.Graphic
    Accessible.name: qsTr("Crop area")

    function pixels(rect) {
        return Qt.rect(rect.x * width, rect.y * height, rect.width * width, rect.height * height)
    }
    function setPixels(left, top, w, h) {
        if (width <= 0 || height <= 0)
            return
        overlay.selection = Qt.rect(left / width, top / height, w / width, h / height)
    }

    // Whether the box has the locked aspect, within rounding.
    function hasAspect() {
        const box = pixels(selection)
        return !locked || (box.height > 0 && Math.abs(box.width / box.height / ratio - 1) < 0.01)
    }
    // The box at the locked aspect with the same area and center, shrunk to fit the photo. Keeping
    // the area, not fitting inside, lets ratios be tried in turn without the box dwindling.
    function lockBox() {
        if (!locked || width <= 0 || height <= 0)
            return
        const box = pixels(selection)
        const area = Math.max(1, box.width * box.height)
        let w = Math.sqrt(area * ratio), h = w / ratio
        const scale = Math.min(1, width / w, height / h)
        w *= scale
        h *= scale
        const left = Math.max(0, Math.min(width - w, box.x + box.width / 2 - w / 2))
        const top = Math.max(0, Math.min(height - h, box.y + box.height / 2 - h / 2))
        setPixels(left, top, w, h)
    }

    // The box turned a quarter: its width becomes its height, kept centered and inside the photo.
    function swapBox() {
        const box = pixels(selection)
        let w = box.height, h = box.width
        const scale = Math.min(1, width / w, height / h)
        w *= scale
        h *= scale
        const left = Math.max(0, Math.min(width - w, box.x + box.width / 2 - w / 2))
        const top = Math.max(0, Math.min(height - h, box.y + box.height / 2 - h / 2))
        setPixels(left, top, w, h)
    }

    Canvas {
        id: guides
        anchors.fill: parent

        onPaint: {
            const ctx = getContext("2d")
            ctx.clearRect(0, 0, width, height)
            const left = overlay.selection.x * width
            const top = overlay.selection.y * height
            const w = overlay.selection.width * width
            const h = overlay.selection.height * height
            ctx.fillStyle = theme.photo.cropShade
            ctx.fillRect(0, 0, width, top)
            ctx.fillRect(0, top + h, width, height - top - h)
            ctx.fillRect(0, top, left, h)
            ctx.fillRect(left + w, top, width - left - w, h)
            ctx.strokeStyle = theme.photo.cropFrame
            ctx.lineWidth = 1
            ctx.strokeRect(left + 0.5, top + 0.5, Math.max(0, w - 1), Math.max(0, h - 1))

            ctx.strokeStyle = theme.photo.cropGuide
            ctx.beginPath()
            const across = function(fraction) {
                ctx.moveTo(left + w * fraction, top)
                ctx.lineTo(left + w * fraction, top + h)
                ctx.moveTo(left, top + h * fraction)
                ctx.lineTo(left + w, top + h * fraction)
            }
            if (overlay.guide === 0) {
                across(1 / 3)
                across(2 / 3)
            } else if (overlay.guide === 1) {
                for (let part = 1; part < 8; ++part)
                    across(part / 8)
            } else if (overlay.guide === 2) {
                ctx.moveTo(left, top)
                ctx.lineTo(left + w, top + h)
                ctx.moveTo(left + w, top)
                ctx.lineTo(left, top + h)
            } else {
                across(0.382)
                across(0.618)
            }
            ctx.stroke()

            // Corner brackets and edge ticks show where the box takes hold.
            ctx.strokeStyle = theme.photo.cropHandle
            ctx.lineWidth = 3
            const arm = Math.min(overlay.handleSize, w / 3, h / 3)
            ctx.beginPath()
            for (const corner of [[left, top, 1, 1], [left + w, top, -1, 1], [left, top + h, 1, -1],
                                  [left + w, top + h, -1, -1]]) {
                ctx.moveTo(corner[0] + corner[2] * arm, corner[1])
                ctx.lineTo(corner[0], corner[1])
                ctx.lineTo(corner[0], corner[1] + corner[3] * arm)
            }
            ctx.moveTo(left + w / 2 - arm / 2, top)
            ctx.lineTo(left + w / 2 + arm / 2, top)
            ctx.moveTo(left + w / 2 - arm / 2, top + h)
            ctx.lineTo(left + w / 2 + arm / 2, top + h)
            ctx.moveTo(left, top + h / 2 - arm / 2)
            ctx.lineTo(left, top + h / 2 + arm / 2)
            ctx.moveTo(left + w, top + h / 2 - arm / 2)
            ctx.lineTo(left + w, top + h / 2 + arm / 2)
            ctx.stroke()

            ctx.strokeStyle = theme.photo.cropLine
            ctx.lineWidth = 2
            ctx.beginPath()
            for (const line of overlay.guideLines) {
                ctx.moveTo(line.x1 * width, line.y1 * height)
                ctx.lineTo(line.x2 * width, line.y2 * height)
            }
            ctx.stroke()

            if (overlay.drawingLine) {
                ctx.strokeStyle = theme.photo.cropDrawnLine
                ctx.lineWidth = 2
                ctx.beginPath()
                ctx.moveTo(overlay.lineStart.x, overlay.lineStart.y)
                ctx.lineTo(overlay.lineEnd.x, overlay.lineEnd.y)
                ctx.stroke()
            }
        }

        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
    }
    onSelectionChanged: guides.requestPaint()
    onDrawingLinesChanged: {
        drawingLine = false
        guides.requestPaint()
    }
    onGuideLinesChanged: guides.requestPaint()

    // A Level or Guided line, over the box and its handles.
    MouseArea {
        anchors.fill: parent
        enabled: overlay.drawingLines
        visible: overlay.drawingLines
        cursorShape: Qt.CrossCursor
        function clamped(mouse) {
            return Qt.point(Math.max(0, Math.min(width, mouse.x)), Math.max(0, Math.min(height, mouse.y)))
        }
        onPressed: function(mouse) {
            overlay.lineStart = clamped(mouse)
            overlay.lineEnd = overlay.lineStart
            overlay.drawingLine = true
            guides.requestPaint()
        }
        onPositionChanged: function(mouse) {
            if (!pressed)
                return
            overlay.lineEnd = clamped(mouse)
            guides.requestPaint()
        }
        onReleased: function(mouse) {
            overlay.lineEnd = clamped(mouse)
            overlay.drawingLine = false
            guides.requestPaint()
            const dx = overlay.lineEnd.x - overlay.lineStart.x, dy = overlay.lineEnd.y - overlay.lineStart.y
            // Too short to tell a direction.
            if (Math.hypot(dx, dy) >= 10)
                overlay.lineDrawn(overlay.lineStart, overlay.lineEnd)
        }
        onCanceled: {
            overlay.drawingLine = false
            guides.requestPaint()
        }
    }
    onGuideChanged: guides.requestPaint()
    onVisibleChanged: if (visible) guides.requestPaint()

    MouseArea {
        id: drag
        anchors.fill: parent
        enabled: !overlay.drawingLines
        hoverEnabled: true
        // "new", "move", or "resize" with the edges taken.
        property string mode: ""
        property bool takeLeft: false
        property bool takeRight: false
        property bool takeTop: false
        property bool takeBottom: false
        property point start
        property rect startBox
        property rect previous

        function clampX(x) { return Math.max(0, Math.min(width, x)) }
        function clampY(y) { return Math.max(0, Math.min(height, y)) }

        // The edges under the pointer: a corner takes two, an edge one, nowhere none.
        function edgesAt(x, y) {
            const box = overlay.pixels(overlay.selection)
            const reach = overlay.handleSize
            const inY = y >= box.y - reach && y <= box.y + box.height + reach
            const inX = x >= box.x - reach && x <= box.x + box.width + reach
            return {
                left: inY && Math.abs(x - box.x) <= reach,
                right: inY && Math.abs(x - box.x - box.width) <= reach,
                top: inX && Math.abs(y - box.y) <= reach,
                bottom: inX && Math.abs(y - box.y - box.height) <= reach
            }
        }
        function whole() {
            const s = overlay.selection
            return s.x <= 0.0005 && s.y <= 0.0005 && s.width >= 0.999 && s.height >= 0.999
        }
        function inside(x, y) {
            const box = overlay.pixels(overlay.selection)
            return x > box.x && x < box.x + box.width && y > box.y && y < box.y + box.height
        }

        cursorShape: {
            if (!containsMouse)
                return Qt.CrossCursor
            const edges = edgesAt(mouseX, mouseY)
            if ((edges.left && edges.top) || (edges.right && edges.bottom))
                return Qt.SizeFDiagCursor
            if ((edges.right && edges.top) || (edges.left && edges.bottom))
                return Qt.SizeBDiagCursor
            if (edges.left || edges.right)
                return Qt.SizeHorCursor
            if (edges.top || edges.bottom)
                return Qt.SizeVerCursor
            return inside(mouseX, mouseY) && !whole() ? Qt.SizeAllCursor : Qt.CrossCursor
        }

        onPressed: function(mouse) {
            previous = overlay.selection
            startBox = overlay.pixels(overlay.selection)
            start = Qt.point(clampX(mouse.x), clampY(mouse.y))
            const edges = edgesAt(mouse.x, mouse.y)
            // A box too small to tell its edges apart: the nearer ones win.
            if (edges.left && edges.right) {
                edges.left = mouse.x < startBox.x + startBox.width / 2
                edges.right = !edges.left
            }
            if (edges.top && edges.bottom) {
                edges.top = mouse.y < startBox.y + startBox.height / 2
                edges.bottom = !edges.top
            }
            takeLeft = edges.left
            takeRight = edges.right
            takeTop = edges.top
            takeBottom = edges.bottom
            if (takeLeft || takeRight || takeTop || takeBottom)
                mode = "resize"
            else if (inside(mouse.x, mouse.y) && !whole())
                mode = "move"
            else
                mode = "new"
        }

        // A box from the anchor toward the pointer, of the locked aspect when there is one, inside
        // the photo. dirX and dirY are the sides of the anchor it grows to.
        function fromAnchor(ax, ay, px, py, dirX, dirY) {
            const maxW = dirX > 0 ? width - ax : ax
            const maxH = dirY > 0 ? height - ay : ay
            let w = Math.min(Math.abs(px - ax), maxW)
            let h = Math.min(Math.abs(py - ay), maxH)
            if (overlay.locked) {
                w = Math.max(w, h * overlay.ratio)
                h = w / overlay.ratio
                if (w > maxW) {
                    w = maxW
                    h = w / overlay.ratio
                }
                if (h > maxH) {
                    h = maxH
                    w = h * overlay.ratio
                }
            }
            return Qt.rect(dirX > 0 ? ax : ax - w, dirY > 0 ? ay : ay - h, w, h)
        }

        // A box from the gesture, unless it would leave the straightened or tilted photo.
        function place(left, top, w, h) {
            if (overlay.fits && width > 0 && height > 0
                && !overlay.fits(Qt.rect(left / width, top / height, w / width, h / height)))
                return
            overlay.setPixels(left, top, w, h)
        }

        function update(x, y) {
            const px = clampX(x), py = clampY(y)
            const box = startBox
            if (mode === "move") {
                const left = Math.max(0, Math.min(width - box.width, box.x + px - start.x))
                const top = Math.max(0, Math.min(height - box.height, box.y + py - start.y))
                place(left, top, box.width, box.height)
                return
            }
            if (mode === "new") {
                const r = fromAnchor(start.x, start.y, px, py, px >= start.x ? 1 : -1, py >= start.y ? 1 : -1)
                place(r.x, r.y, r.width, r.height)
                return
            }
            const corner = (takeLeft || takeRight) && (takeTop || takeBottom)
            if (corner) {
                const ax = takeLeft ? box.x + box.width : box.x
                const ay = takeTop ? box.y + box.height : box.y
                const r = fromAnchor(ax, ay, takeLeft ? Math.min(px, ax) : Math.max(px, ax),
                                     takeTop ? Math.min(py, ay) : Math.max(py, ay),
                                     takeLeft ? -1 : 1, takeTop ? -1 : 1)
                place(r.x, r.y, r.width, r.height)
                return
            }
            if (!overlay.locked) {
                let left = box.x, top = box.y, right = box.x + box.width, bottom = box.y + box.height
                if (takeLeft) left = Math.min(px, right)
                if (takeRight) right = Math.max(px, left)
                if (takeTop) top = Math.min(py, bottom)
                if (takeBottom) bottom = Math.max(py, top)
                place(left, top, right - left, bottom - top)
                return
            }
            // One edge of a locked box: the other dimension follows, centered across.
            if (takeLeft || takeRight) {
                const ax = takeLeft ? box.x + box.width : box.x
                const cy = box.y + box.height / 2
                let w = takeLeft ? Math.max(0, ax - px) : Math.max(0, px - ax)
                let h = w / overlay.ratio
                const maxH = 2 * Math.min(cy, height - cy)
                if (h > maxH) {
                    h = maxH
                    w = h * overlay.ratio
                }
                place(takeLeft ? ax - w : ax, cy - h / 2, w, h)
            } else {
                const ay = takeTop ? box.y + box.height : box.y
                const cx = box.x + box.width / 2
                let h = takeTop ? Math.max(0, ay - py) : Math.max(0, py - ay)
                let w = h * overlay.ratio
                const maxW = 2 * Math.min(cx, width - cx)
                if (w > maxW) {
                    w = maxW
                    h = w / overlay.ratio
                }
                place(cx - w / 2, takeTop ? ay - h : ay, w, h)
            }
        }

        onPositionChanged: function(mouse) {
            if (pressed)
                update(mouse.x, mouse.y)
        }
        onReleased: function(mouse) {
            update(mouse.x, mouse.y)
            if (overlay.selection.width * width < overlay.minimum || overlay.selection.height * height < overlay.minimum)
                overlay.selection = previous
            mode = ""
            if (overlay.selection !== previous)
                overlay.edited()
        }
        onCanceled: {
            overlay.selection = previous
            mode = ""
        }
    }
}
