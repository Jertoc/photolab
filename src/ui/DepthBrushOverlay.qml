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
        void backend.revision
        return area.containsMouse && width > 0 && height > 0
            ? backend.brushOutline(pointer.x / width, pointer.y / height, brushRadius) : []
    }
    onOutlineChanged: cursor.requestPaint()
    // The trail's outlines, one each time the pointer moves while painting.
    property var trail: []
    readonly property int revision: backend.revision
    // The stroke developed (or undone): its trail is the photo's now.
    onRevisionChanged: if (!area.pressed) clearTrail()
    function clearTrail() {
        trail = []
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
            ctx.reset()
            ctx.fillStyle = overlay.brushErase ? "rgba(200, 200, 200, 0.35)"
                          : overlay.brush === 0 ? "rgba(60, 200, 90, 0.35)" : "rgba(240, 140, 40, 0.35)"
            for (const points of overlay.trail) {
                if (points.length < 3)
                    continue
                overlay.polygon(ctx, points)
                ctx.fill()
            }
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
            for (const pass of [{color: "rgba(0, 0, 0, 0.6)", width: 3}, {color: "white", width: 1.5}]) {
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
        onReleased: backend.finishAdjustment()
        onCanceled: backend.finishAdjustment()
    }
}
