import QtQuick

// Heal and clone spots on the photo as shown (issue #24), laid over the photo as painted. Each spot's
// circle shows; the chosen spot's is drawn stronger, with its source's circle dashed and a line from
// the source to it. A click elsewhere on the photo places a spot there (RetouchPanel.place), and
// the circle the next spot covers follows the pointer. Pressing a spot chooses it; dragging moves
// it, and dragging the chosen spot's source moves the source. The backend maps the circles through
// the photo's turns, geometry, and crop, and the dragged points back, so they stay on the part of the
// photo they were put on. A press dragged further than the system's drag distance places nothing.
// The handles have accessible names and take the keyboard focus by Tab while the spots are editable:
// focusing a spot's circle chooses it (so [, ], and Delete act on it), and the arrow keys move the
// focused circle or source by a pixel as shown, ten with Shift, each press one undo step.
//
// The photo is photoRect in this item: all of it at Fit; at 1:1 (issue #24, slice 2) the overlay
// covers the viewport and photoRect follows the photo's pan, and a drag from a press that isn't on a
// handle pans the view (pan) rather than placing a spot.
Item {
    id: overlay
    // Where the photo is, in this item's pixels.
    property rect photoRect: Qt.rect(0, 0, width, height)
    property int chosen: -1
    property bool editable: false
    // The next spot's radius in half diagonals.
    property real spotRadius: 0.02
    signal adjusting()
    signal choose(int index)
    signal place(real x, real y)
    // A drag on the photo, not on a handle, by (dx, dy) pixels since the last.
    signal pan(real dx, real dy)
    // A point of this item as fractions of the photo, and back.
    function toPhoto(x, y) {
        return Qt.point((x - photoRect.x) / photoRect.width, (y - photoRect.y) / photoRect.height)
    }
    function fromPhoto(p) {
        return Qt.point(photoRect.x + p.x * photoRect.width, photoRect.y + p.y * photoRect.height)
    }
    readonly property bool hasPhoto: photoRect.width > 0 && photoRect.height > 0

    readonly property var shapes: {
        void backend.revision
        return visible ? backend.spotShapes() : []
    }
    property point pointer: Qt.point(-1, -1)
    readonly property var pointerOutline: {
        void backend.revision
        const at = hasPhoto ? toPhoto(pointer.x, pointer.y) : Qt.point(-1, -1)
        return editable && placing.containsMouse && at.x >= 0 && at.x <= 1 && at.y >= 0 && at.y <= 1
            ? backend.brushOutline(at.x, at.y, spotRadius) : []
    }
    onShapesChanged: outlines.requestPaint()
    onChosenChanged: outlines.requestPaint()
    onPointerOutlineChanged: outlines.requestPaint()
    onWidthChanged: outlines.requestPaint()
    onHeightChanged: outlines.requestPaint()
    onPhotoRectChanged: outlines.requestPaint()

    // The radius a spot's circle shows at, in this item's pixels: its outline's farthest point.
    function shownRadius(shape) {
        if (!shape || !shape.target || !shape.outline)
            return 0
        let r = 0
        for (const p of shape.outline)
            r = Math.max(r, Math.hypot((p.x - shape.target.x) * photoRect.width, (p.y - shape.target.y) * photoRect.height))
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
                if (!points || points.length < 2)
                    return
                ctx.setLineDash(dashed === "dotted" ? [2, 3] : dashed ? [5, 4] : [])
                ctx.beginPath()
                const rect = overlay.photoRect
                ctx.moveTo(rect.x + points[0].x * rect.width, rect.y + points[0].y * rect.height)
                for (let i = 1; i < points.length; ++i)
                    ctx.lineTo(rect.x + points[i].x * rect.width, rect.y + points[i].y * rect.height)
                ctx.stroke()
            }
            // A dark line under a light one, so the circles show on any photo. Eye spots (slice 3)
            // are tinted, red eye's red and pet eye's amber, with their pupil dotted inside.
            const tint = {redeye: "#ff8a80", peteye: "#ffd54f"}
            for (const pass of [{color: "rgba(0, 0, 0, 0.6)", width: 3, dark: true}, {color: "white", width: 1.25}]) {
                for (let i = 0; i < overlay.shapes.length; ++i) {
                    const shape = overlay.shapes[i]
                    ctx.strokeStyle = pass.dark ? pass.color : (tint[shape.type] ?? pass.color)
                    ctx.lineWidth = i === overlay.chosen ? pass.width + 1 : pass.width
                    line(shape.outline, false)
                    line(shape.pupilOutline, "dotted")
                    if (i !== overlay.chosen)
                        continue
                    line(shape.sourceOutline, true)
                    if (shape.source && shape.target)
                        line([shape.source, shape.target], true)
                }
                ctx.strokeStyle = pass.color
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
        property point last
        onPressed: function(mouse) {
            pressedAt = Qt.point(mouse.x, mouse.y)
            last = pressedAt
        }
        onPositionChanged: function(mouse) {
            overlay.pointer = Qt.point(mouse.x, mouse.y)
            if (pressed) {
                overlay.pan(mouse.x - last.x, mouse.y - last.y)
                last = Qt.point(mouse.x, mouse.y)
            }
        }
        onClicked: function(mouse) {
            if (Math.hypot(mouse.x - pressedAt.x, mouse.y - pressedAt.y) > Qt.styleHints.startDragDistance)
                return
            const at = overlay.toPhoto(mouse.x, mouse.y)
            if (overlay.hasPhoto && at.x >= 0 && at.x <= 1 && at.y >= 0 && at.y <= 1)
                overlay.place(at.x, at.y)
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
        x: (visible ? overlay.fromPhoto(point).x : 0) - size / 2
        y: (visible ? overlay.fromPhoto(point).y : 0) - size / 2
        width: size
        height: size
        // Tab skips it while hidden or not editable.
        activeFocusOnTab: true
        enabled: overlay.editable
        onActiveFocusChanged: {
            if (activeFocus && !source)
                overlay.choose(spot)
        }
        Keys.onPressed: function(event) {
            const step = event.modifiers & Qt.ShiftModifier ? 10 : 1
            const dx = event.key === Qt.Key_Left ? -step : event.key === Qt.Key_Right ? step : 0
            const dy = event.key === Qt.Key_Up ? -step : event.key === Qt.Key_Down ? step : 0
            if ((!dx && !dy) || !overlay.editable || !overlay.hasPhoto || !point)
                return
            const at = overlay.fromPhoto(point)
            const to = overlay.toPhoto(at.x + dx, at.y + dy)
            overlay.adjusting()
            backend.moveSpot(spot, source, to.x, to.y)
            backend.finishAdjustment()
            event.accepted = true
        }
        // The keyboard focus, drawn around the circle.
        Rectangle {
            objectName: "focusRing"
            anchors.fill: parent
            anchors.margins: -3
            radius: width / 2
            color: "transparent"
            border.color: theme.accent
            border.width: 2
            visible: handle.activeFocus
        }
        Accessible.role: Accessible.Button
        Accessible.name: source ? qsTr("Source of spot %1").arg(spot + 1)
                         : shape && shape.type === "redeye" ? qsTr("Red eye %1").arg(spot + 1)
                         : shape && shape.type === "peteye" ? qsTr("Pet eye %1").arg(spot + 1)
                         : qsTr("Spot %1").arg(spot + 1)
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
                if (!pressed || !overlay.hasPhoto)
                    return
                const at = mapToItem(overlay, mouse.x, mouse.y)
                const to = overlay.toPhoto(at.x + offset.x, at.y + offset.y)
                backend.moveSpot(handle.spot, handle.source, to.x, to.y)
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
