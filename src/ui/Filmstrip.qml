import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Develop's strip of catalog thumbnails, below a bar that resizes it and hides it (issue #254). Only
// tiles in view hold a thumbnail, and a hidden strip holds none.
ColumnLayout {
    id: holder
    property bool cropping: false
    // The most a tile's height may take of the window, so the photo keeps the most of a short one.
    property real room: 1000
    readonly property bool shown: workspace.filmstripOpen
    readonly property real tileHeight: Math.min(workspace.filmstripHeight, Math.max(workspace.filmstripMinimum, room))
    // Tiles keep one shape.
    readonly property real tileWidth: Math.round(tileHeight * 105 / 77)

    // Emitted after a tile selects its photo.
    signal photoSelected()

    onShownChanged: if (shown) reveal.play()
    readonly property RevealAnimation reveal: RevealAnimation { target: strip }

    function choose(index) {
        if (index < 0 || index >= strip.count || cropping || backend.catalogTransfer)
            return
        backend.select(index)
        strip.positionViewAtIndex(index, ListView.Contain)
        photoSelected()
    }

    spacing: 0

    RowLayout {
        Layout.fillWidth: true
        spacing: theme.spacing.s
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
        Keys.onLeftPressed: holder.choose(backend.selected - 1)
        Keys.onRightPressed: holder.choose(backend.selected + 1)
        clip: true
        cacheBuffer: 0
        highlightMoveDuration: theme.motion.reveal
        model: backend.photoModel
        currentIndex: backend.selected
        delegate: Button {
            id: tile
            required property int index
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
                chosen: backend.selected === tile.index
                ringed: strip.activeFocus && theme.focusVisible
            }
            contentItem: ColumnLayout {
                spacing: 2
                Image {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    cache: false
                    source: tile.requestedKey
                        ? "image://photos/thumb/" + tile.index + "/" + tile.thumbnailRevision : ""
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
