pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: library
    required property var editor
    readonly property var libraryModel: editor.libraryModel
    required property color panelColor
    required property color borderColor
    required property color accentColor
    required property real cornerRadius
    signal photoActivated(int sourceRow)

    property string focusedPath: ""
    property real savedOffset: 0
    readonly property int currentSourceRow: grid.currentItem?.sourceRow ?? -1
    readonly property bool canCull: currentSourceRow >= 0 && !editor.catalogTransfer
    property int cullingRevision: 0
    readonly property var currentCulling: {
        const revision = cullingRevision
        return editor.photoCulling(currentSourceRow)
    }

    function setCulling(rating, flag, label) {
        if (canCull)
            editor.setPhotoCulling(currentSourceRow, rating, flag, label)
    }

    Connections {
        target: library.editor
        function onPhotoCullingChanged(row) {
            if (row < 0 || row === library.currentSourceRow)
                ++library.cullingRevision
        }
    }

    function focusGrid() {
        grid.forceActiveFocus()
    }

    function openPhoto(path) {
        const sourceRow = libraryModel.sourceRowForPath(path)
        if (sourceRow < 0)
            return
        rememberPosition(path)
        photoActivated(sourceRow)
    }

    function rememberPosition(path = libraryModel.pathAt(grid.currentIndex)) {
        focusedPath = path
        savedOffset = grid.contentY - grid.originY
    }

    onVisibleChanged: {
        if (visible)
            Qt.callLater(restorePosition)
    }

    function restorePosition() {
        if (!visible)
            return
        grid.forceLayout()
        const row = libraryModel.rowForPath(focusedPath)
        grid.currentIndex = row < 0 && grid.count > 0 ? 0 : row
        grid.contentY = grid.originY + Math.max(0, Math.min(savedOffset, grid.contentHeight - grid.height))
        focusGrid()
    }

    Connections {
        target: library.libraryModel
        function onModelReset() {
            if (library.libraryModel.rowForPath(library.focusedPath) < 0) {
                library.focusedPath = ""
                library.savedOffset = 0
            }
            Qt.callLater(library.restorePosition)
        }
    }

    ColumnLayout {
        anchors.fill: parent

        ComboBox {
            id: folderPicker
            objectName: "libraryFolder"
            Layout.fillWidth: true
            Accessible.name: qsTr("Source folder")
            model: [qsTr("All folders")].concat(library.libraryModel.folders)
            currentIndex: Math.max(0, library.libraryModel.folders.indexOf(library.libraryModel.folder) + 1)
            onActivated: function(index) {
                library.libraryModel.folder = index === 0 ? "" : library.libraryModel.folders[index - 1]
                library.focusedPath = ""
                library.savedOffset = 0
                library.restorePosition()
            }
        }

        RowLayout {
            Layout.fillWidth: true
            ComboBox {
                Accessible.name: qsTr("Rating")
                enabled: library.canCull
                model: [qsTr("Unrated"), "★", "★★", "★★★", "★★★★", "★★★★★"]
                currentIndex: library.currentCulling.rating ?? 0
                onActivated: function(index) {
                    library.setCulling(index, library.currentCulling.flag, library.currentCulling.label)
                    library.focusGrid()
                }
            }
            ComboBox {
                Accessible.name: qsTr("Flag")
                enabled: library.canCull
                model: [qsTr("Rejected"), qsTr("Unflagged"), qsTr("Picked")]
                currentIndex: (library.currentCulling.flag ?? 0) + 1
                onActivated: function(index) {
                    library.setCulling(library.currentCulling.rating, index - 1, library.currentCulling.label)
                    library.focusGrid()
                }
            }
            ComboBox {
                id: colorLabelPicker
                Accessible.name: qsTr("Color label")
                enabled: library.canCull
                model: [qsTr("No label"), qsTr("Red"), qsTr("Yellow"), qsTr("Green"), qsTr("Blue"), qsTr("Purple")]
                currentIndex: library.currentCulling.label ?? 0
                onActivated: function(index) {
                    library.setCulling(library.currentCulling.rating, library.currentCulling.flag, index)
                    library.focusGrid()
                }
            }
        }

        GridView {
            id: grid
            objectName: "libraryGrid"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            cacheBuffer: 0
            cellWidth: width / Math.max(1, Math.floor(width / 145))
            cellHeight: 112
            activeFocusOnTab: true
            keyNavigationEnabled: true
            model: library.libraryModel
            ScrollBar.vertical: ScrollBar {}
            Keys.onPressed: function(event) {
                if (!library.canCull ||
                        (event.modifiers !== Qt.NoModifier && event.modifiers !== Qt.KeypadModifier))
                    return
                const culling = library.currentCulling
                if (event.key >= Qt.Key_0 && event.key <= Qt.Key_5)
                    library.setCulling(event.key - Qt.Key_0, culling.flag, culling.label)
                else if (event.key === Qt.Key_P || event.key === Qt.Key_X || event.key === Qt.Key_U)
                    library.setCulling(culling.rating, event.key === Qt.Key_P ? 1 : event.key === Qt.Key_X ? -1 : 0, culling.label)
                else
                    return
                event.accepted = true
            }
            Keys.onReturnPressed: library.openPhoto(library.libraryModel.pathAt(currentIndex))
            Keys.onEnterPressed: library.openPhoto(library.libraryModel.pathAt(currentIndex))

            delegate: Button {
                id: tile
                required property int index
                required property string photoName
                required property string photoPath
                required property int sourceRow
                width: grid.cellWidth - 8
                height: grid.cellHeight - 8
                Accessible.name: photoName
                hoverEnabled: true
                property bool initialized: false
                property string requestedPath: ""
                property int thumbnailRevision: 0
                property int cullingRevision: 0
                readonly property var culling: {
                    const revision = cullingRevision
                    return library.editor.photoCulling(sourceRow)
                }
                readonly property bool inViewport: library.visible && visible &&
                    y < grid.contentY + grid.height && y + height > grid.contentY

                function syncThumbnail() {
                    if (!initialized)
                        return
                    const path = inViewport ? photoPath : ""
                    if (path === requestedPath)
                        return
                    if (requestedPath)
                        library.editor.releaseThumbnail(requestedPath)
                    requestedPath = path
                    if (requestedPath)
                        library.editor.requestThumbnail(requestedPath)
                }

                Component.onCompleted: {
                    initialized = true
                    syncThumbnail()
                }
                Component.onDestruction: if (requestedPath && library.editor) library.editor.releaseThumbnail(requestedPath)
                onInViewportChanged: syncThumbnail()
                onPhotoPathChanged: syncThumbnail()

                Connections {
                    target: library.editor
                    function onPhotoCullingChanged(row) {
                        if (row < 0 || row === tile.sourceRow)
                            ++tile.cullingRevision
                    }
                    function onThumbnailChanged(path) {
                        if (path === tile.requestedPath)
                            ++tile.thumbnailRevision
                    }
                }

                onClicked: {
                    grid.currentIndex = index
                    library.openPhoto(photoPath)
                }

                background: Rectangle {
                    radius: library.cornerRadius
                    color: library.panelColor
                    border.color: grid.currentIndex === tile.index ? library.accentColor : library.borderColor
                    border.width: grid.currentIndex === tile.index ? 2 : 1
                }

                contentItem: ColumnLayout {
                    spacing: 4
                    Image {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        cache: false
                        source: tile.requestedPath
                            ? "image://photos/thumb/" + tile.sourceRow + "/" + tile.thumbnailRevision : ""
                        fillMode: Image.PreserveAspectFit
                    }
                    Label {
                        objectName: "libraryTileCulling"
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        visible: text.length > 0
                        textFormat: Text.PlainText
                        elide: Text.ElideRight
                        text: {
                            const labels = []
                            if (tile.culling.flag !== 0)
                                labels.push(tile.culling.flag > 0 ? qsTr("Picked") : qsTr("Rejected"))
                            if (tile.culling.rating > 0)
                                labels.push("★".repeat(tile.culling.rating))
                            if (tile.culling.label > 0)
                                labels.push(colorLabelPicker.model[tile.culling.label])
                            return labels.join(" · ")
                        }
                    }
                    Label {
                        Layout.fillWidth: true
                        text: tile.photoName
                        textFormat: Text.PlainText
                        elide: Text.ElideMiddle
                    }
                }
            }
        }
    }
}
