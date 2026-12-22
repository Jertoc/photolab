import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Point curves (issue #13): RGB, Red, Green, and Blue, each drawn from what develop applies.
// Click to add a point, drag to move it between its neighbours, double-click to remove it. With
// the graph focused, [ and ] choose a point, Insert or + adds one after it, the arrow keys move it
// (Shift for 10), and Delete removes it.
ColumnLayout {
    id: editor
    property bool canEdit: false
    // 0 RGB, 1 Red, 2 Green, 3 Blue, as backend.setCurve numbers them.
    property int channel: 0
    property int selected: -1
    // While this editor stores a curve; any other change of the points (undo, another photo, reset)
    // ends a drag and clears the selection, so a key or move never edits a point it didn't choose.
    property bool storing: false
    // The photo and points last shown, to tell a real change from a refresh that rebuilt the same
    // list: another photo with the same points is still a change.
    property string shownPoints: ""
    function shownKey() { return JSON.stringify([backend.selected, editor.channel, editor.points]) }
    Component.onCompleted: shownPoints = shownKey()
    // Points being shown: the stored ones, or the identity's two ends.
    readonly property var points: {
        const stored = backend.curves[channel]
        return stored && stored.length ? stored.map(p => [p[0], p[1]]) : [[0, 0], [255, 255]]
    }
    readonly property var channelNames: [qsTr("RGB"), qsTr("Red"), qsTr("Green"), qsTr("Blue")]
    readonly property var inks: [theme.text.primary, theme.photo.curveRed, theme.photo.curveGreen, theme.photo.curveBlue]

    // Emitted before a curve changes, so the window shows the edit.
    signal adjusting()

    function store(points) {
        editor.adjusting()
        editor.storing = true
        const stored = backend.setCurve(editor.channel, points)
        editor.storing = false
        return stored
    }
    function finish() { backend.finishAdjustment() }
    function moved(index, x, y) {
        const pts = editor.points.map(p => p.slice())
        const low = index > 0 ? pts[index - 1][0] + 1 : 0
        const high = index < pts.length - 1 ? pts[index + 1][0] - 1 : 255
        pts[index] = [Math.round(Math.max(low, Math.min(high, x))), Math.round(Math.max(0, Math.min(255, y)))]
        return pts
    }
    function addPoint(x, y) {
        const pts = editor.points.map(p => p.slice())
        const px = Math.round(Math.max(0, Math.min(255, x)))
        if (pts.length >= 16 || pts.some(p => p[0] === px))
            return -1
        let at = pts.findIndex(p => p[0] > px)
        if (at < 0)
            at = pts.length
        pts.splice(at, 0, [px, Math.round(Math.max(0, Math.min(255, y)))])
        return editor.store(pts) ? at : -1
    }
    // A point on the curve halfway between the selected point (or the first) and the next.
    function insertPoint() {
        const pts = editor.points
        const from = Math.max(0, Math.min(editor.selected, pts.length - 2))
        const x = Math.round((pts[from][0] + pts[from + 1][0]) / 2)
        if (x <= pts[from][0] || x >= pts[from + 1][0])
            return -1
        const at = editor.addPoint(x, backend.curveSamples(editor.channel, 256)[x] * 255)
        editor.finish()
        return at
    }
    function removePoint(index) {
        const pts = editor.points.map(p => p.slice())
        if (index < 0 || index >= pts.length || pts.length <= 2)
            return false
        pts.splice(index, 1)
        editor.store(pts)
        editor.finish()
        editor.selected = Math.min(index, editor.points.length - 1)
        return true
    }
    function describe() {
        if (editor.selected < 0 || editor.selected >= editor.points.length)
            return qsTr("%1 curve, %2 points").arg(editor.channelNames[editor.channel]).arg(editor.points.length)
        const p = editor.points[editor.selected]
        return qsTr("%1 curve, point %2 of %3: input %4, output %5").arg(editor.channelNames[editor.channel])
            .arg(editor.selected + 1).arg(editor.points.length).arg(p[0]).arg(p[1])
    }

    onChannelChanged: { selected = -1; graph.requestPaint() }
    onPointsChanged: {
        const now = shownKey()
        if (now === shownPoints)
            return
        shownPoints = now
        if (!storing) {
            area.dragging = false
            selected = -1
        } else if (selected >= points.length) {
            selected = -1
        }
        graph.requestPaint()
    }
    onSelectedChanged: graph.requestPaint()
    spacing: 2

    RowLayout {
        Layout.fillWidth: true
        Label { Layout.fillWidth: true; text: qsTr("Curve"); color: theme.text.secondary }
        ActionButton {
            objectName: "resetCurve"
            horizontalPadding: 6
            Layout.preferredHeight: 34
            text: qsTr("Reset curve")
            enabled: editor.canEdit && (backend.curves[editor.channel] || []).length > 0
            onClicked: {
                editor.store([])
                editor.finish()
                editor.selected = -1
            }
        }
    }
    RowLayout {
        Layout.fillWidth: true
        spacing: 2
        Repeater {
            model: editor.channelNames
            delegate: ActionButton {
                required property int index
                required property string modelData
                objectName: "curveChannel" + index
                Layout.fillWidth: true
                Layout.preferredHeight: 34
                horizontalPadding: 2
                text: modelData
                highlighted: editor.channel === index
                Accessible.name: qsTr("%1 curve").arg(modelData)
                onClicked: editor.channel = index
            }
        }
    }
    Rectangle {
        Layout.fillWidth: true
        Layout.preferredHeight: width
        color: theme.surface.sunken
        radius: theme.radii.control
        border.width: area.activeFocus && theme.focusVisible ? theme.focus.width : 0
        border.color: theme.focus.ring

        Canvas {
            id: graph
            objectName: "curveGraph"
            anchors.fill: parent
            anchors.margins: 8
            property color ink: editor.inks[editor.channel]
            property color guide: theme.border.subtle
            onInkChanged: requestPaint()
            onGuideChanged: requestPaint()
            onWidthChanged: requestPaint()
            onHeightChanged: requestPaint()
            Connections {
                target: backend
                function onChanged() { graph.requestPaint() }
            }
            function toX(value) { return value / 255 * width }
            function toY(value) { return height - value / 255 * height }
            onPaint: {
                const ctx = getContext("2d")
                ctx.clearRect(0, 0, width, height)
                ctx.strokeStyle = guide
                ctx.lineWidth = 1
                for (let i = 1; i < 4; ++i) {
                    ctx.beginPath(); ctx.moveTo(width * i / 4, 0); ctx.lineTo(width * i / 4, height); ctx.stroke()
                    ctx.beginPath(); ctx.moveTo(0, height * i / 4); ctx.lineTo(width, height * i / 4); ctx.stroke()
                }
                ctx.beginPath(); ctx.moveTo(0, height); ctx.lineTo(width, 0); ctx.stroke()
                const samples = backend.curveSamples(editor.channel, 129)
                ctx.strokeStyle = ink
                ctx.lineWidth = 2
                ctx.beginPath()
                for (let i = 0; i < samples.length; ++i) {
                    const x = i / (samples.length - 1) * width, y = height - samples[i] * height
                    if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y)
                }
                ctx.stroke()
                for (let i = 0; i < editor.points.length; ++i) {
                    const p = editor.points[i]
                    ctx.beginPath()
                    ctx.arc(toX(p[0]), toY(p[1]), i === editor.selected ? 6 : 4, 0, 2 * Math.PI)
                    ctx.fillStyle = i === editor.selected ? theme.accent : ink
                    ctx.fill()
                }
            }
        }

        MouseArea {
            id: area
            objectName: "curveArea"
            anchors.fill: graph
            enabled: editor.canEdit
            activeFocusOnTab: true
            cursorShape: Qt.CrossCursor
            // The panel scrolls: without this its Flickable takes a vertical drag of a point.
            preventStealing: true
            property bool dragging: false
            Accessible.role: Accessible.Graphic
            Accessible.name: editor.describe()
            Accessible.description: qsTr("[ and ] choose a point, Insert adds one, the arrow keys move it, and Delete removes it.")
            Accessible.focusable: true
            function value(mouse) { return [mouse.x / width * 255, (height - mouse.y) / height * 255] }
            function nearest(mouse) {
                let best = -1, distance = 12
                for (let i = 0; i < editor.points.length; ++i) {
                    const p = editor.points[i]
                    const d = Math.hypot(graph.toX(p[0]) - mouse.x, graph.toY(p[1]) - mouse.y)
                    if (d <= distance) { best = i; distance = d }
                }
                return best
            }
            onPressed: function(mouse) {
                forceActiveFocus()
                const hit = nearest(mouse)
                if (hit >= 0) {
                    editor.selected = hit
                } else {
                    const v = value(mouse)
                    editor.selected = editor.addPoint(v[0], v[1])
                }
                dragging = editor.selected >= 0
            }
            onPositionChanged: function(mouse) {
                if (!dragging || editor.selected < 0)
                    return
                const v = value(mouse)
                editor.store(editor.moved(editor.selected, v[0], v[1]))
            }
            onReleased: { dragging = false; editor.finish() }
            onCanceled: { dragging = false; editor.finish() }
            onDoubleClicked: function(mouse) {
                // The second press started a drag; removing ends it, so moving on doesn't pull the
                // neighbouring point to the cursor.
                dragging = false
                const hit = nearest(mouse)
                if (hit >= 0)
                    editor.removePoint(hit)
                editor.selected = -1
            }
            Keys.onPressed: function(event) {
                if (event.key === Qt.Key_BracketLeft || event.key === Qt.Key_BracketRight) {
                    const count = editor.points.length
                    const step = event.key === Qt.Key_BracketRight ? 1 : count - 1
                    editor.selected = editor.selected < 0 ? 0 : (editor.selected + step) % count
                    event.accepted = true
                    return
                }
                if (event.key === Qt.Key_Insert || event.key === Qt.Key_Plus) {
                    const added = editor.insertPoint()
                    if (added >= 0)
                        editor.selected = added
                    event.accepted = true
                    return
                }
                if (editor.selected < 0)
                    return
                if (event.key === Qt.Key_Delete || event.key === Qt.Key_Backspace) {
                    editor.removePoint(editor.selected)
                    event.accepted = true
                    return
                }
                const step = event.modifiers & Qt.ShiftModifier ? 10 : 1
                const dx = event.key === Qt.Key_Left ? -step : event.key === Qt.Key_Right ? step : 0
                const dy = event.key === Qt.Key_Down ? -step : event.key === Qt.Key_Up ? step : 0
                if (!dx && !dy)
                    return
                const p = editor.points[editor.selected]
                editor.store(editor.moved(editor.selected, p[0] + dx, p[1] + dy))
                editor.finish()
                event.accepted = true
            }
        }
    }
}
