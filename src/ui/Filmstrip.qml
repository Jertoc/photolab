import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Develop's strip of catalog thumbnails, below a bar that resizes it and hides it (issue #254). Only
// tiles in view hold a thumbnail, and a hidden strip holds none. It shows every photo, or only the marked
// ones that Library sent to Develop (issue #291), with a button back to all.
ColumnLayout {
    id: holder
    property bool cropping: false
    // The most a tile's height may take of the window, so the photo keeps the most of a short one.
    property real room: 1000
    readonly property bool shown: workspace.filmstripOpen
    readonly property real tileHeight: Math.min(workspace.filmstripHeight, Math.max(workspace.filmstripMinimum, room))
    // Tiles keep one shape.
    readonly property real tileWidth: Math.round(tileHeight * 105 / 77)

    readonly property bool markedOnly: backend.markedModel.keys.length > 0
    // The open photo's place in the strip, which marks, removals, and Library's order move too.
    readonly property int current: {
        if (!markedOnly)
            return backend.selected
        void backend.markedModel.rowsRevision
        return backend.markedModel.rowForKey(backend.photoKey)
    }

    // Emitted after a tile selects its photo.
    signal photoSelected()

    onShownChanged: if (shown) reveal.play()
    readonly property RevealAnimation reveal: RevealAnimation { target: strip }

    function choose(index) {
        if (index < 0 || index >= strip.count || cropping || backend.catalogTransfer)
            return
        backend.select(markedOnly ? backend.markedModel.sourceRowAt(index) : index)
        strip.positionViewAtIndex(index, ListView.Contain)
        photoSelected()
    }

    spacing: 0

    RowLayout {
        Layout.fillWidth: true
        spacing: theme.spacing.s
        Label {
            objectName: "filmstripMarked"
            visible: holder.markedOnly
            text: qsTr("Marked photos (%1)").arg(strip.count)
            font.pixelSize: theme.fontSize.caption
        }
        ActionButton {
            objectName: "filmstripShowAll"
            visible: holder.markedOnly
            enabled: !backend.catalogTransfer
            Layout.preferredHeight: 22
            verticalPadding: 0
            horizontalPadding: theme.spacing.m
            topInset: 0
            bottomInset: 0
            font.pixelSize: theme.fontSize.caption
            text: qsTr("Show all photos")
            onClicked: {
                backend.markedModel.keys = []
                if (holder.shown)
                    strip.forceActiveFocus(Qt.MouseFocusReason)
            }
        }
        PanelGrip {
            objectName: "filmstripGrip"
            Layout.fillWidth: true
            Layout.preferredHeight: 16
            upright: false
            direction: -1
            size: holder.tileHeight
            // Holds its place while the strip is hidden, so the button beside it stays put.
            enabled: holder.shown
            opacity: enabled ? 1 : 0
            Accessible.name: qsTr("Resize the filmstrip")
            onResized: size => workspace.filmstripHeight = size
        }
        IconButton {
            objectName: "filmstripToggle"
            Layout.preferredWidth: 28
            Layout.preferredHeight: 18
            padding: 0
            iconName: holder.shown ? "chevron-down" : "chevron-up"
            Accessible.name: holder.shown ? qsTr("Hide the filmstrip") : qsTr("Show the filmstrip")
            onClicked: workspace.filmstripOpen = !workspace.filmstripOpen
        }
    }
    ListView {
        id: strip
        objectName: "filmstrip"
        Layout.fillWidth: true
        Layout.preferredHeight: holder.tileHeight + 4
        visible: holder.shown
        orientation: ListView.Horizontal
        spacing: 8
        // One stop for Tab: the arrows choose the photo beside the open one.
        activeFocusOnTab: true
        Accessible.role: Accessible.List
        Accessible.name: qsTr("Filmstrip")
        Keys.onLeftPressed: holder.choose(holder.current - 1)
        Keys.onRightPressed: holder.choose(holder.current + 1)
        clip: true
        cacheBuffer: 0
        highlightMoveDuration: theme.motion.reveal
        model: holder.markedOnly ? backend.markedModel : backend.photoModel
        currentIndex: holder.current
        // A new model puts the view on its first photo, and changed rows can move it off the open one.
        onModelChanged: Qt.callLater(showOpen)
        Connections {
            target: backend.markedModel
            function onRowsRevisionChanged() { Qt.callLater(strip.showOpen) }
        }
        function showOpen() {
            currentIndex = Qt.binding(() => holder.current)
            positionViewAtIndex(currentIndex, ListView.Contain)
        }
        delegate: Button {
            id: tile
            required property int index
            required property int sourceRow
            required property string photoName
            required property string photoKey
            // Counts this photo's thumbnail changes (a model role: only its own tile reloads, issue #244).
            required property int thumbnailRevision
            property bool initialized: false
            property string requestedKey: ""
            readonly property bool inViewport: visible &&
                x < strip.contentX + strip.width && x + width > strip.contentX

            function syncThumbnailRequest() {
                if (!initialized)
                    return
                const key = inViewport ? photoKey : ""
                if (key === requestedKey)
                    return
                if (requestedKey)
                    backend.releaseThumbnail(requestedKey)
                requestedKey = key
                if (requestedKey)
                    backend.requestThumbnail(requestedKey)
            }

            Component.onCompleted: {
                initialized = true
                syncThumbnailRequest()
            }
            Component.onDestruction: if (requestedKey && backend) backend.releaseThumbnail(requestedKey)
            onInViewportChanged: syncThumbnailRequest()
            onPhotoKeyChanged: syncThumbnailRequest()

            width: holder.tileWidth
            height: holder.tileHeight
            focusPolicy: Qt.NoFocus
            Accessible.name: photoName
            enabled: !holder.cropping && !backend.catalogTransfer
            onClicked: {
                strip.forceActiveFocus(Qt.MouseFocusReason)
                holder.choose(index)
            }
            background: TileFrame {
                hovered: tile.hovered
                pressed: tile.pressed
                chosen: backend.selected === tile.sourceRow
                ringed: strip.activeFocus && theme.focusVisible
            }
            contentItem: ColumnLayout {
                spacing: 2
                Image {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    cache: false
                    source: tile.requestedKey
                        ? "image://photos/thumb/" + tile.sourceRow + "/" + tile.thumbnailRevision : ""
                    fillMode: Image.PreserveAspectCrop
                    clip: true
                }
                Label {
                    Layout.fillWidth: true
                    text: tile.photoName
                    color: tile.enabled ? theme.text.primary : theme.text.disabled
                    textFormat: Text.PlainText
                    elide: Text.ElideMiddle
                    font.pixelSize: theme.fontSize.caption
                }
            }
        }
    }
}
