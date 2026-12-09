import QtQuick

Item {
    id: overlay
    property rect selection: Qt.rect(0, 0, 1, 1)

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
            ctx.fillStyle = "#99000000"
            ctx.fillRect(0, 0, width, top)
            ctx.fillRect(0, top + h, width, height - top - h)
            ctx.fillRect(0, top, left, h)
            ctx.fillRect(left + w, top, width - left - w, h)
            ctx.strokeStyle = "#ddffffff"
            ctx.lineWidth = 1
            ctx.strokeRect(left + 0.5, top + 0.5, Math.max(0, w - 1), Math.max(0, h - 1))
            ctx.strokeStyle = "#99ffffff"
            ctx.beginPath()
            for (let part = 1; part < 3; ++part) {
                ctx.moveTo(left + w * part / 3, top)
                ctx.lineTo(left + w * part / 3, top + h)
                ctx.moveTo(left, top + h * part / 3)
                ctx.lineTo(left + w, top + h * part / 3)
            }
            ctx.stroke()
        }

        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
    }
    onSelectionChanged: guides.requestPaint()
    onVisibleChanged: if (visible) guides.requestPaint()

    MouseArea {
        anchors.fill: parent
        cursorShape: Qt.CrossCursor
        property point start
        property rect previous

        function normalized(x, y) {
            return Qt.point(Math.max(0, Math.min(1, x / width)), Math.max(0, Math.min(1, y / height)))
        }

        onPressed: function(mouse) {
            start = normalized(mouse.x, mouse.y)
            previous = overlay.selection
        }
        function updateSelection(x, y) {
            const end = normalized(x, y)
            overlay.selection = Qt.rect(Math.min(start.x, end.x), Math.min(start.y, end.y),
                                        Math.abs(start.x - end.x), Math.abs(start.y - end.y))
        }
        onPositionChanged: function(mouse) {
            if (pressed)
                updateSelection(mouse.x, mouse.y)
        }
        onReleased: function(mouse) {
            updateSelection(mouse.x, mouse.y)
            if (overlay.selection.width * width < 3 || overlay.selection.height * height < 3)
                overlay.selection = previous
        }
        onCanceled: overlay.selection = previous
    }
}
