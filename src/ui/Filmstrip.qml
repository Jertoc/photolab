import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The detail view's strip of catalog thumbnails. Only tiles in view hold a thumbnail.
ListView {
    id: strip
    property bool cropping: false

    // Emitted after a tile selects its photo.
    signal photoSelected()

    objectName: "filmstrip"
    orientation: ListView.Horizontal
    spacing: 8
    clip: true
    cacheBuffer: 0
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

        width: 105
        height: 77
        Accessible.name: photoName
        enabled: !strip.cropping && !backend.catalogTransfer
        onClicked: {
            backend.select(index)
            strip.photoSelected()
        }
        background: Rectangle {
            radius: theme.radii.control
            color: tile.pressed ? theme.surface.pressed : tile.hovered ? theme.surface.hover : theme.surface.card
            border.color: backend.selected === tile.index || tile.visualFocus ? theme.accent : theme.border.subtle
            border.width: backend.selected === tile.index || tile.visualFocus ? 2 : 1
        }
        contentItem: ColumnLayout {
            spacing: 2
            Image {
                Layout.fillWidth: true
                Layout.preferredHeight: 42
                cache: false
                source: tile.requestedKey
                    ? "image://photos/thumb/" + tile.index + "/" + tile.thumbnailRevision : ""
                fillMode: Image.PreserveAspectCrop
                clip: true
            }
            Label {
                Layout.fillWidth: true
                text: tile.photoName
                textFormat: Text.PlainText
                elide: Text.ElideMiddle
                font.pixelSize: theme.fontSize.caption
            }
        }
    }
}
