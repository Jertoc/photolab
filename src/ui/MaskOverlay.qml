import QtQuick

// The chosen mask's outlines and handles over the photo as shown (issue #22), laid over the photo as
// painted. The backend maps them through the photo's turns, geometry, and crop, and a dragged
// handle back, so they stay on the part of the photo the mask was put on. Of a combined mask (slice
// 4), the chosen part's: its handles move, strokes paint, and clicks pick colors for it. The handles
// have accessible names and take the keyboard focus by Tab; the arrow keys move the focused one by a
// pixel as shown, ten with Shift, each press one undo step.
Item {
    id: overlay
    property int maskIndex: -1
    property int maskPart: 0
    readonly property var shape: {
        void backend.editRevision
        return maskIndex >= 0 ? backend.maskShape(maskIndex, maskPart) : ({})
    }
    readonly property var handles: shape.handles || []
    signal adjusting()

    // A brush mask (slice 2): a drag paints a stroke with these, and the brush's outline follows the
    // pointer, as the photo's turns, geometry, and crop shape it.
    property bool painting: false
    property real brushRadius: 0.05
    property int brushFeather: 50
    property int brushFlow: 100
    property bool brushErase: false
    property point pointer: Qt.point(-1, -1)
    readonly property var brushOutline: {
        void backend.editRevision
        return painting && brush.containsMouse && width > 0 && height > 0
            ? backend.brushOutline(pointer.x / width, pointer.y / height, brushRadius) : []
    }
    onBrushOutlineChanged: outlines.requestPaint()

    onShapeChanged: outlines.requestPaint()
    onWidthChanged: outlines.requestPaint()
    onHeightChanged: outlines.requestPaint()

    Canvas {
        id: outlines
        objectName: "maskOutlines"
        anchors.fill: parent
        onPaint: {
            const ctx = getContext("2d")
            ctx.reset()
            const lines = (overlay.shape.outlines || []).slice()
            if (overlay.brushOutline.length > 1)
                lines.push(overlay.brushOutline)
            // A dark line under a light one, so the outline shows on any photo; later lines (the
            // linear mask's end, the radial mask's feather) dashed.
            for (const pass of [{color: theme.photo.outlineDark, width: 3}, {color: theme.photo.outlineLight, width: 1.5}]) {
                for (let l = 0; l < lines.length; ++l) {
                    const points = lines[l]
                    if (points.length < 2)
                        continue
                    ctx.strokeStyle = pass.color
                    ctx.lineWidth = pass.width
                    ctx.setLineDash(l > 0 && !overlay.painting ? [6, 4] : [])
                    ctx.beginPath()
                    ctx.moveTo(points[0].x * width, points[0].y * height)
                    for (let i = 1; i < points.length; ++i)
                        ctx.lineTo(points[i].x * width, points[i].y * height)
                    ctx.stroke()
                }
            }
        }
    }

    MouseArea {
        id: brush
        objectName: "brushArea"
        anchors.fill: parent
        enabled: overlay.painting
        visible: overlay.painting
        hoverEnabled: true
        preventStealing: true
        cursorShape: Qt.CrossCursor
        // Off the photo the stroke goes on along its edge, so a stroke can reach the very edge.
        function at(mouse) {
            return Qt.point(Math.max(0, Math.min(1, mouse.x / width)), Math.max(0, Math.min(1, mouse.y / height)))
        }
        onPositionChanged: function(mouse) {
            overlay.pointer = Qt.point(mouse.x, mouse.y)
            if (pressed) {
                const p = at(mouse)
                backend.extendBrushStroke(p.x, p.y)
            }
        }
        onPressed: function(mouse) {
            overlay.pointer = Qt.point(mouse.x, mouse.y)
            overlay.adjusting()
            const p = at(mouse)
            backend.beginBrushStroke(overlay.maskIndex, p.x, p.y, overlay.brushRadius, overlay.brushFeather,
                                     overlay.brushFlow, overlay.brushErase, overlay.maskPart)
        }
        onReleased: backend.finishAdjustment()
        onCanceled: backend.finishAdjustment()
    }

    // A color range mask (slice 3): a click picks the color there as its only sample, a Shift-click
    // adds one.
    MouseArea {
        objectName: "sampleArea"
        anchors.fill: parent
        readonly property bool sampling: overlay.maskIndex >= 0 && overlay.shape.kind === "color"
        enabled: sampling
        visible: sampling
        cursorShape: Qt.CrossCursor
        onClicked: function(mouse) {
            if (width <= 0 || height <= 0)
                return
            overlay.adjusting()
            // Taken at once when the photo without masks is ready, or once a worker has made it.
            backend.pickMaskColor(overlay.maskIndex, mouse.x / width, mouse.y / height,
                                    (mouse.modifiers & Qt.ShiftModifier) !== 0, overlay.maskPart)
        }
    }

    Repeater {
        model: overlay.handles.length
        delegate: Rectangle {
            id: handle
            required property int index
            readonly property var point: overlay.handles[index]
            readonly property real size: index === 0 ? 16 : 13
            objectName: "maskHandle" + index
            visible: point !== undefined && point !== null
            x: (visible ? point.x * overlay.width : 0) - size / 2
            y: (visible ? point.y * overlay.height : 0) - size / 2
            width: size
            height: size
            radius: size / 2
            color: index === 0 ? theme.photo.handleFill : theme.surface.clear
            border.color: index === 0 ? theme.photo.handleBorder : theme.photo.handleFill
            border.width: 2
            // Tab skips it while hidden.
            activeFocusOnTab: true
            Keys.onPressed: function(event) {
                const step = event.modifiers & Qt.ShiftModifier ? 10 : 1
                const dx = event.key === Qt.Key_Left ? -step : event.key === Qt.Key_Right ? step : 0
                const dy = event.key === Qt.Key_Up ? -step : event.key === Qt.Key_Down ? step : 0
                if ((!dx && !dy) || !point || overlay.width <= 0 || overlay.height <= 0)
                    return
                overlay.adjusting()
                backend.moveMaskHandle(overlay.maskIndex, index, (point.x * overlay.width + dx) / overlay.width,
                                       (point.y * overlay.height + dy) / overlay.height, overlay.maskPart)
                backend.finishAdjustment()
                event.accepted = true
            }
            Accessible.role: Accessible.Button
            // Linear: start, end, and the middle that moves both; radial: the center and the ends of
            // its two axes.
            Accessible.name: overlay.shape.kind === "linear"
                             ? [qsTr("Gradient start"), qsTr("Gradient end"), qsTr("Gradient middle")][index] ?? ""
                             : overlay.shape.kind === "radial"
                             ? [qsTr("Mask center"), qsTr("Mask width"), qsTr("Mask height")][index] ?? ""
                             : ""
            // The keyboard focus, drawn around the handle.
            Rectangle {
                objectName: "focusRing"
                anchors.centerIn: parent
                width: parent.width + 8
                height: parent.height + 8
                radius: width / 2
                color: theme.surface.clear
                border.color: theme.focus.ring
                border.width: 2
                visible: handle.activeFocus
            }
            Rectangle {
                anchors.centerIn: parent
                width: parent.width + 2
                height: parent.height + 2
                radius: width / 2
                color: theme.surface.clear
                border.color: theme.photo.handleHalo
                visible: handle.index !== 0
            }
            MouseArea {
                // A larger target than the dot.
                anchors.centerIn: parent
                width: 28
                height: 28
                preventStealing: true
                cursorShape: Qt.SizeAllCursor
                // Where in the handle it was pressed, so the handle doesn't jump to the pointer.
                property point offset
                onPressed: function(mouse) {
                    const at = mapToItem(overlay, mouse.x, mouse.y)
                    offset = Qt.point(handle.x + handle.width / 2 - at.x, handle.y + handle.height / 2 - at.y)
                    overlay.adjusting()
                }
                onPositionChanged: function(mouse) {
                    if (!pressed || overlay.width <= 0 || overlay.height <= 0)
                        return
                    const at = mapToItem(overlay, mouse.x, mouse.y)
                    backend.moveMaskHandle(overlay.maskIndex, handle.index, (at.x + offset.x) / overlay.width,
                                           (at.y + offset.y) / overlay.height, overlay.maskPart)
                }
                onReleased: backend.finishAdjustment()
                onCanceled: backend.finishAdjustment()
            }
        }
    }
}
