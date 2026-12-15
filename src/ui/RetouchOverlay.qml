import QtQuick

// Heal and clone spots on the photo as shown (issue #24), laid over the photo as painted. Each spot's
// circle shows; the chosen spot's is drawn stronger, with its source's circle dashed and a line from
// the source to it. A click elsewhere on the photo places a spot there (RetouchPanel.place), and
// the circle the next spot covers follows the pointer. Pressing a spot chooses it; dragging moves
// it, and dragging the chosen spot's source moves the source. The backend maps the circles through
// the photo's turns, geometry, and crop, and the dragged points back, so they stay on the part of the
// photo they were put on. A press dragged further than the system's drag distance places nothing.
// The handles have accessible names; reaching them by keyboard is a follow-up, as for mask handles.
Item {
    id: overlay
    property int chosen: -1
    property bool editable: false
    // The next spot's radius in half diagonals.
    property real spotRadius: 0.02
    signal adjusting()
    signal choose(int index)
    signal place(real x, real y)

    readonly property var shapes: {
        void backend.revision
        return visible ? backend.spotShapes() : []
    }
    property point pointer: Qt.point(-1, -1)
    readonly property var pointerOutline: {
        void backend.revision
        return editable && placing.containsMouse && width > 0 && height > 0
            ? backend.brushOutline(pointer.x / width, pointer.y / height, spotRadius) : []
    }
    onShapesChanged: outlines.requestPaint()
    onChosenChanged: outlines.requestPaint()
    onPointerOutlineChanged: outlines.requestPaint()
    onWidthChanged: outlines.requestPaint()
    onHeightChanged: outlines.requestPaint()

    // The radius a spot's circle shows at, in this item's pixels: its outline's farthest point.
    function shownRadius(shape) {
        if (!shape || !shape.target || !shape.outline)
            return 0
        let r = 0
        for (const p of shape.outline)
            r = Math.max(r, Math.hypot((p.x - shape.target.x) * width, (p.y - shape.target.y) * height))
        return r
    }

    Canvas {
        id: outlines
        objectName: "spotOutlines"
        anchors.fill: parent
        onPaint: {
            const ctx = getContext("2d")
            ctx.reset()
            const line = (points, dashed) => {
                if (points.length < 2)
                    return
                ctx.setLineDash(dashed ? [5, 4] : [])
                ctx.beginPath()
                ctx.moveTo(points[0].x * width, points[0].y * height)
                for (let i = 1; i < points.length; ++i)
                    ctx.lineTo(points[i].x * width, points[i].y * height)
                ctx.stroke()
            }
            // A dark line under a light one, so the circles show on any photo.
            for (const pass of [{color: "rgba(0, 0, 0, 0.6)", width: 3}, {color: "white", width: 1.25}]) {
                ctx.strokeStyle = pass.color
                for (let i = 0; i < overlay.shapes.length; ++i) {
                    const shape = overlay.shapes[i]
                    ctx.lineWidth = i === overlay.chosen ? pass.width + 1 : pass.width
                    line(shape.outline, false)
                    if (i !== overlay.chosen)
                        continue
                    line(shape.sourceOutline, true)
                    if (shape.source && shape.target)
                        line([shape.source, shape.target], true)
                }
                ctx.lineWidth = pass.width
                line(overlay.pointerOutline, true)
            }
        }
    }

    MouseArea {
        id: placing
        objectName: "spotArea"
        anchors.fill: parent
        enabled: overlay.editable
        hoverEnabled: true
        cursorShape: Qt.CrossCursor
        // Where the press began: a drag from it is not a click, so it places no spot.
        property point pressedAt
        onPressed: function(mouse) { pressedAt = Qt.point(mouse.x, mouse.y) }
        onPositionChanged: function(mouse) { overlay.pointer = Qt.point(mouse.x, mouse.y) }
        onClicked: function(mouse) {
            if (Math.hypot(mouse.x - pressedAt.x, mouse.y - pressedAt.y) > Qt.styleHints.startDragDistance)
                return
            if (width > 0 && height > 0)
                overlay.place(mouse.x / width, mouse.y / height)
        }
    }

    // A handle for each spot's circle, and one for the chosen spot's source, drawn by the canvas.
    component SpotHandle: Item {
        id: handle
        required property int spot
        required property bool source
        readonly property var shape: spot >= 0 && spot < overlay.shapes.length ? overlay.shapes[spot] : null
        readonly property var point: shape ? (source ? shape.source : shape.target) : null
        // At least a comfortable target.
        readonly property real size: Math.max(20, 2 * overlay.shownRadius(shape))
        visible: point !== undefined && point !== null
        x: (visible ? point.x * overlay.width : 0) - size / 2
        y: (visible ? point.y * overlay.height : 0) - size / 2
        width: size
        height: size
        Accessible.role: Accessible.Button
        Accessible.name: source ? qsTr("Source of spot %1").arg(spot + 1) : qsTr("Spot %1").arg(spot + 1)
        MouseArea {
            anchors.fill: parent
            enabled: overlay.editable
            preventStealing: true
            cursorShape: Qt.SizeAllCursor
            // Where in the circle it was pressed, so it doesn't jump to the pointer.
            property point offset
            onPressed: function(mouse) {
                const at = mapToItem(overlay, mouse.x, mouse.y)
                offset = Qt.point(handle.x + handle.width / 2 - at.x, handle.y + handle.height / 2 - at.y)
                overlay.choose(handle.spot)
                overlay.adjusting()
            }
            onPositionChanged: function(mouse) {
                if (!pressed || overlay.width <= 0 || overlay.height <= 0)
                    return
                const at = mapToItem(overlay, mouse.x, mouse.y)
                backend.moveSpot(handle.spot, handle.source, (at.x + offset.x) / overlay.width,
                                 (at.y + offset.y) / overlay.height)
            }
            onReleased: backend.finishAdjustment()
            onCanceled: backend.finishAdjustment()
        }
    }
    Repeater {
        model: overlay.shapes.length
        delegate: SpotHandle {
            required property int index
            objectName: "spotTarget" + index
            spot: index
            source: false
        }
    }
    // The chosen spot's source, above the circles.
    SpotHandle {
        objectName: "spotSource"
        spot: overlay.chosen
        source: true
        z: 1
    }
}
