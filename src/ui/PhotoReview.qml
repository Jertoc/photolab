pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ColumnLayout {
    id: review
    required property var editor
    required property bool compare
    required property list<string> keys
    signal back()
    signal removePhoto(string key)

    property int revision: 0
    property real zoom: 1
    property real centerX: 0.5
    property real centerY: 0.5

    function nameForKey(key) {
        return editor.libraryModel.nameForKey(key)
    }

    function changeZoom(multiplier) {
        zoom = Math.min(8, Math.max(1, zoom * multiplier))
        if (zoom === 1) {
            centerX = 0.5
            centerY = 0.5
        }
    }

    Component.onCompleted: {
        if (compare)
            editor.setCompareKeys(keys)
        backButton.forceActiveFocus()
    }

    Connections {
        target: review.editor
        function onCompareChanged() { ++review.revision }
    }

    RowLayout {
        Layout.fillWidth: true
        ActionButton {
            id: backButton
            text: qsTr("Back to library")
            onClicked: review.back()
        }
        Item { Layout.fillWidth: true }
        IconButton {
            visible: review.compare
            iconName: "minus"
            Accessible.name: qsTr("Zoom out")
            enabled: review.zoom > 1
            onClicked: review.changeZoom(1 / 1.25)
        }
        ActionButton {
            visible: review.compare
            text: qsTr("Fit")
            onClicked: review.changeZoom(1 / review.zoom)
        }
        IconButton {
            objectName: "compareZoomIn"
            visible: review.compare
            iconName: "plus"
            Accessible.name: qsTr("Zoom in")
            enabled: review.zoom < 8
            onClicked: review.changeZoom(1.25)
        }
    }

    RowLayout {
        visible: review.compare
        Layout.fillWidth: true
        Layout.fillHeight: true

        Repeater {
            model: review.compare ? review.keys : []
            delegate: ColumnLayout {
                id: pane
                required property int index
                required property string modelData
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.preferredWidth: 1
                Label {
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    text: review.nameForKey(pane.modelData)
                    textFormat: Text.PlainText
                    elide: Text.ElideMiddle
                }
                Item {
                    id: viewport
                    objectName: "compareViewport" + pane.index
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    readonly property bool hasPreview: {
                        const revision = review.revision
                        return review.editor.comparePreviewAvailable(pane.index)
                    }
                    Image {
                        id: photo
                        objectName: "compareImage" + pane.index
                        source: viewport.hasPreview ? "image://photos/compare/" + pane.index + "/" + review.revision : ""
                        cache: false
                        readonly property real fitScale: sourceSize.width > 0 && sourceSize.height > 0
                            ? Math.min(viewport.width / sourceSize.width, viewport.height / sourceSize.height) : 0
                        width: sourceSize.width * fitScale * review.zoom
                        height: sourceSize.height * fitScale * review.zoom
                        x: width <= viewport.width ? (viewport.width - width) / 2
                            : Math.min(0, Math.max(viewport.width - width, viewport.width / 2 - width * review.centerX))
                        y: height <= viewport.height ? (viewport.height - height) / 2
                            : Math.min(0, Math.max(viewport.height - height, viewport.height / 2 - height * review.centerY))
                    }
                    Label {
                        anchors.centerIn: parent
                        visible: !viewport.hasPreview
                        text: review.editor.compareLoading ? qsTr("Loading preview…") : qsTr("Preview unavailable")
                    }
                    MouseArea {
                        id: pointer
                        anchors.fill: parent
                        enabled: viewport.hasPreview
                        cursorShape: review.zoom <= 1 ? Qt.ArrowCursor : pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor
                        property point previous
                        onPressed: mouse => previous = Qt.point(mouse.x, mouse.y)
                        onPositionChanged: mouse => {
                            if (!pressed || review.zoom <= 1)
                                return
                            if (photo.width > viewport.width) {
                                const edge = viewport.width / (2 * photo.width)
                                const center = edge - (photo.x + mouse.x - previous.x) / photo.width
                                review.centerX = Math.max(edge, Math.min(1 - edge, center))
                            }
                            if (photo.height > viewport.height) {
                                const edge = viewport.height / (2 * photo.height)
                                const center = edge - (photo.y + mouse.y - previous.y) / photo.height
                                review.centerY = Math.max(edge, Math.min(1 - edge, center))
                            }
                            previous = Qt.point(mouse.x, mouse.y)
                        }
                        onWheel: wheel => {
                            if (wheel.angleDelta.y !== 0)
                                review.changeZoom(Math.pow(1.25, wheel.angleDelta.y / 120))
                        }
                    }
                }
            }
        }
    }

    GridView {
        id: survey
        objectName: "photoSurvey"
        visible: !review.compare
        Layout.fillWidth: true
        Layout.fillHeight: true
        cellWidth: width / Math.max(1, Math.min(3, Math.floor(width / 190)))
        cellHeight: 218
        cacheBuffer: 0
        clip: true
        model: review.compare ? [] : review.keys
        ScrollBar.vertical: AppScrollBar {}
        delegate: ColumnLayout {
            id: entry
            required property string modelData
            width: survey.cellWidth - 12
            height: survey.cellHeight - 12
            property int revision: 0
            property string requestedKey: ""
            readonly property bool inViewport: visible && y < survey.contentY + survey.height && y + height > survey.contentY

            function syncThumbnail() {
                const key = inViewport ? modelData : ""
                if (key === requestedKey)
                    return
                if (requestedKey)
                    review.editor.releaseThumbnail(requestedKey)
                requestedKey = key
                if (requestedKey)
                    review.editor.requestThumbnail(requestedKey)
            }

            Component.onCompleted: syncThumbnail()
            Component.onDestruction: if (requestedKey && review.editor) review.editor.releaseThumbnail(requestedKey)
            onInViewportChanged: syncThumbnail()
            onModelDataChanged: syncThumbnail()

            Connections {
                target: review.editor
                function onThumbnailChanged(key) {
                    if (key === entry.requestedKey)
                        ++entry.revision
                }
            }

            Image {
                Layout.fillWidth: true
                Layout.fillHeight: true
                fillMode: Image.PreserveAspectFit
                cache: false
                source: entry.requestedKey
                    ? "image://photos/thumb/" + review.editor.libraryModel.sourceRowForKey(entry.requestedKey) + "/" + entry.revision
                    : ""
            }
            Label {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: review.nameForKey(entry.modelData)
                textFormat: Text.PlainText
                elide: Text.ElideMiddle
            }
            ActionButton {
                objectName: "removeSurveyPhoto"
                text: qsTr("Remove from survey")
                onClicked: review.removePhoto(entry.modelData)
            }
        }
    }
}
