import QtQuick

// Lens blur's brushes (issue #25 slice 2) over the photo as painted: a drag paints a stroke of the
// chosen brush, Focus (0) or Blur (1), and the brush's outline follows the pointer, shaped by the
// photo's turns, geometry, and crop. While a stroke is painted the photo isn't developed again; the
// trail shows where it went, green for Focus, orange for Blur, gray for Erase, until it ends and the
// photo shows it.
Item {
    id: overlay
    property int brush: -1
    property real brushRadius: 0.05
    property int brushFeather: 50
    property int brushFlow: 100
    property bool brushErase: false
    property point pointer: Qt.point(-1, -1)
    signal adjusting()
    readonly property var outline: {
        void backend.editRevision
        return area.containsMouse && width > 0 && height > 0
            ? backend.brushOutline(pointer.x / width, pointer.y / height, brushRadius) : []
    }
    onOutlineChanged: cursor.requestPaint()
    // The trail's outlines, one for each point the stroke takes; the canvas paints only those it
    // hasn't, and all of them again only when cleared or resized.
    property var trail: []
    property int trailPainted: 0
    onWidthChanged: { trailPainted = 0; trailCanvas.requestPaint() }
    onHeightChanged: { trailPainted = 0; trailCanvas.requestPaint() }
    readonly property int revision: backend.revision
    // The stroke developed (or undone): its trail is the photo's now.
    onRevisionChanged: if (!area.pressed) clearTrail()
    function clearTrail() {
        trail = []
        trailPainted = 0
        trailCanvas.requestPaint()
    }

    function polygon(ctx, points) {
        ctx.beginPath()
        ctx.moveTo(points[0].x * width, points[0].y * height)
        for (let i = 1; i < points.length; ++i)
            ctx.lineTo(points[i].x * width, points[i].y * height)
        ctx.closePath()
    }

    Canvas {
        id: trailCanvas
        objectName: "depthBrushTrail"
        anchors.fill: parent
        onPaint: {
            const ctx = getContext("2d")
            if (overlay.trailPainted === 0)
                ctx.reset()
            ctx.fillStyle = overlay.brushErase ? theme.photo.brushErase
                          : overlay.brush === 0 ? theme.photo.brushFocus : theme.photo.brushBlur
            for (let i = overlay.trailPainted; i < overlay.trail.length; ++i) {
                if (overlay.trail[i].length < 3)
                    continue
                overlay.polygon(ctx, overlay.trail[i])
                ctx.fill()
            }
            overlay.trailPainted = overlay.trail.length
        }
    }
    Canvas {
        id: cursor
        anchors.fill: parent
        onPaint: {
            const ctx = getContext("2d")
            ctx.reset()
            if (overlay.outline.length < 2)
                return
            for (const pass of [{color: theme.photo.outlineDark, width: 3}, {color: theme.photo.outlineLight, width: 1.5}]) {
                ctx.strokeStyle = pass.color
                ctx.lineWidth = pass.width
                overlay.polygon(ctx, overlay.outline)
                ctx.stroke()
            }
        }
    }

    MouseArea {
        id: area
        objectName: "depthBrushArea"
        anchors.fill: parent
        hoverEnabled: true
        preventStealing: true
        cursorShape: Qt.CrossCursor
        // Off the photo the stroke goes on along its edge, so a stroke can reach the very edge.
        function at(mouse) {
            return Qt.point(Math.max(0, Math.min(1, mouse.x / width)), Math.max(0, Math.min(1, mouse.y / height)))
        }
        function mark() {
            if (overlay.outline.length > 2) {
                overlay.trail.push(overlay.outline)
                trailCanvas.requestPaint()
            }
        }
        onPositionChanged: function(mouse) {
            overlay.pointer = Qt.point(mouse.x, mouse.y)
            if (pressed) {
                const p = at(mouse)
                if (backend.extendDepthStroke(p.x, p.y) === 0)
                    mark()
            }
        }
        onPressed: function(mouse) {
            overlay.pointer = Qt.point(mouse.x, mouse.y)
            overlay.adjusting()
            overlay.clearTrail()
            const p = at(mouse)
            if (backend.beginDepthStroke(overlay.brush, p.x, p.y, overlay.brushRadius, overlay.brushFeather,
                                         overlay.brushFlow, overlay.brushErase) === 0)
                mark()
        }
        // The trail goes with the stroke's end, even when the stroke ended before the release (undo,
        // or the brushes full, while the button was down).
        onReleased: { backend.finishAdjustment(); overlay.clearTrail() }
        onCanceled: { backend.finishAdjustment(); overlay.clearTrail() }
    }
}
