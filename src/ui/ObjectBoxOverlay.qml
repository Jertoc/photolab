import QtQuick

// Select object's box tool (issue #23 slice 4), over the edited photo as painted: a drag draws the
// box around the object, the area outside it dimmed, and its two corners move by dragging or, with
// the keyboard focus (Tab), by the arrow keys: a pixel as shown, ten with Shift. Enter selects,
// Escape (WindowShortcuts) cancels. The box is in fractions of the photo as shown; the backend maps
// it to the unturned photo.
Item {
    id: overlay
    // left, top, right, bottom.
    property var box: [0.25, 0.25, 0.75, 0.75]
    signal moved(var box)
    signal confirmed()

    // The box as shown, in pixels.
    readonly property real boxLeft: box[0] * width
    readonly property real boxTop: box[1] * height
    readonly property real boxRight: box[2] * width
    readonly property real boxBottom: box[3] * height
    // The smallest box, in pixels as shown, so a corner can't pass the other.
    readonly property real minimum: 4

    function clamp(v, low, high) { return Math.max(low, Math.min(high, v)) }
    // Corner 0 (top left) or 1 (bottom right) to (x, y) in pixels, within the photo and the other corner.
    function moveCorner(corner, x, y) {
        if (width <= 0 || height <= 0)
            return
        const b = box.slice()
        if (corner === 0) {
            b[0] = clamp(x, 0, boxRight - minimum) / width
            b[1] = clamp(y, 0, boxBottom - minimum) / height
        } else {
            b[2] = clamp(x, boxLeft + minimum, width) / width
            b[3] = clamp(y, boxTop + minimum, height) / height
        }
        // Within the photo, even a box made smaller than minimum by a smaller window (review of #226).
        moved(b.map(v => clamp(v, 0, 1)))
    }

    // Outside the box, dimmed.
    Repeater {
        model: [Qt.rect(0, 0, overlay.width, overlay.boxTop),
                Qt.rect(0, overlay.boxBottom, overlay.width, overlay.height - overlay.boxBottom),
                Qt.rect(0, overlay.boxTop, overlay.boxLeft, overlay.boxBottom - overlay.boxTop),
                Qt.rect(overlay.boxRight, overlay.boxTop, overlay.width - overlay.boxRight, overlay.boxBottom - overlay.boxTop)]
        delegate: Rectangle {
            required property rect modelData
            x: modelData.x
            y: modelData.y
            width: Math.max(0, modelData.width)
            height: Math.max(0, modelData.height)
            color: theme.photo.boxShade
        }
    }
    // The box: a dark line under a light one, so it shows on any photo.
    Rectangle {
        objectName: "objectBox"
        x: overlay.boxLeft - 1.5
        y: overlay.boxTop - 1.5
        width: overlay.boxRight - overlay.boxLeft + 3
        height: overlay.boxBottom - overlay.boxTop + 3
        color: theme.surface.clear
        border.color: theme.photo.outlineDark
        border.width: 3
        Rectangle {
            anchors.fill: parent
            anchors.margins: 0.75
            color: theme.surface.clear
            border.color: theme.photo.outlineLight
            border.width: 1.5
        }
    }

    // A drag anywhere draws a new box, from where it started to the pointer.
    MouseArea {
        objectName: "objectBoxArea"
        anchors.fill: parent
        preventStealing: true
        cursorShape: Qt.CrossCursor
        property point start
        onPressed: function(mouse) {
            start = Qt.point(overlay.clamp(mouse.x, 0, overlay.width), overlay.clamp(mouse.y, 0, overlay.height))
        }
        onPositionChanged: function(mouse) {
            if (!pressed || overlay.width <= 0 || overlay.height <= 0)
                return
            const x = overlay.clamp(mouse.x, 0, overlay.width), y = overlay.clamp(mouse.y, 0, overlay.height)
            // Too small to be a box yet (a click): the box stays as it was.
            if (Math.abs(x - start.x) < overlay.minimum || Math.abs(y - start.y) < overlay.minimum)
                return
            overlay.moved([Math.min(start.x, x) / overlay.width, Math.min(start.y, y) / overlay.height,
                           Math.max(start.x, x) / overlay.width, Math.max(start.y, y) / overlay.height])
        }
    }

    Repeater {
        model: 2
        delegate: Rectangle {
            id: corner
            required property int index
            readonly property real size: 14
            objectName: "objectBoxCorner" + index
            x: (index === 0 ? overlay.boxLeft : overlay.boxRight) - size / 2
            y: (index === 0 ? overlay.boxTop : overlay.boxBottom) - size / 2
            width: size
            height: size
            color: theme.photo.handleFill
            border.color: theme.photo.handleBorder
            border.width: 2
            activeFocusOnTab: true
            Keys.onPressed: function(event) {
                if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter) && overlay.visible) {
                    overlay.confirmed()
                    event.accepted = true
                    return
                }
                const step = event.modifiers & Qt.ShiftModifier ? 10 : 1
                const dx = event.key === Qt.Key_Left ? -step : event.key === Qt.Key_Right ? step : 0
                const dy = event.key === Qt.Key_Up ? -step : event.key === Qt.Key_Down ? step : 0
                if ((!dx && !dy) || !overlay.visible)
                    return
                overlay.moveCorner(index, x + size / 2 + dx, y + size / 2 + dy)
                event.accepted = true
            }
            Accessible.role: Accessible.Button
            Accessible.name: index === 0 ? qsTr("Box top left corner") : qsTr("Box bottom right corner")
            Accessible.description: qsTr("Arrow keys move the corner, Shift for larger steps; Enter selects the object in the box.")
            Rectangle {
                objectName: "focusRing"
                anchors.centerIn: parent
                width: parent.width + 8
                height: parent.height + 8
                color: theme.surface.clear
                border.color: theme.focus.ring
                border.width: 2
                visible: corner.activeFocus
            }
            MouseArea {
                anchors.centerIn: parent
                width: 28
                height: 28
                preventStealing: true
                cursorShape: Qt.SizeFDiagCursor
                property point offset
                onPressed: function(mouse) {
                    const at = mapToItem(overlay, mouse.x, mouse.y)
                    offset = Qt.point(corner.x + corner.width / 2 - at.x, corner.y + corner.height / 2 - at.y)
                }
                onPositionChanged: function(mouse) {
                    if (!pressed)
                        return
                    const at = mapToItem(overlay, mouse.x, mouse.y)
                    overlay.moveCorner(corner.index, at.x + offset.x, at.y + offset.y)
                }
            }
        }
    }
}
