import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The detail view's strip of catalog thumbnails. Only tiles in view hold a thumbnail.
ListView {
    id: strip
    property color panelColor
    property color lineColor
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
        property bool initialized: false
        property string requestedKey: ""
        property int thumbnailRevision: 0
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

        Connections {
            target: backend
            function onThumbnailChanged(key) {
                if (key === tile.requestedKey)
                    ++tile.thumbnailRevision
            }
        }

        width: 105
        height: 77
        Accessible.name: photoName
        enabled: !strip.cropping && !backend.catalogTransfer
        onClicked: {
            backend.select(index)
            strip.photoSelected()
        }
        background: Rectangle {
            radius: theme.radius
            color: strip.panelColor
            border.color: backend.selected === tile.index ? theme.accent : strip.lineColor
            border.width: backend.selected === tile.index ? 2 : 1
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
                font.pixelSize: 11
            }
        }
    }
}
