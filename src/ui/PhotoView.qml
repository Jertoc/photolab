import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The detail view's photo panel: the fitted or 1:1 photo, the empty state,
// cropping, the offline-original banner, and the photo's name and view toggles.
Rectangle {
    id: view
    property color panelColor
    property color lineColor
    property bool hasPhoto: false
    property bool hasSelection: false
    property bool canImport: false
    property bool cropping: false
    property bool original: false
    property bool actualPixels: false
    property bool wantsDetail: false
    property real pixelRatio: 1
    // Picking a neutral point (issue #13): a click on the fitted photo reports where, as fractions.
    // Picking a point of the photo: a neutral for white balance, or a color to sample.
    property bool picking: false
    property alias cropSelection: cropOverlay.selection
    // The pane beside the edited photo (issue #16): before/after or the pinned reference. Off while
    // cropping and at 1:1, so crop, picking, and the detail view keep to the edited photo.
    readonly property bool split: backend.sideView !== 0 && backend.sideShown && view.hasPhoto && !view.cropping
                                  && !view.wantsDetail

    signal importPhotos()
    signal applyCrop()
    signal cancelCrop()
    signal toggleActualPixels()
    signal toggleOriginal()
    signal picked(real x, real y)

    radius: theme.radius
    border.color: view.lineColor
    color: view.panelColor

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 16
        spacing: 12

        Item {
            id: photoArea
            Layout.fillWidth: true
            Layout.fillHeight: true
            // Side by side, stacked when the area is taller than wide; the side pane comes first in
            // reading order, so it's on the right in Arabic.
            readonly property bool stacked: height > width
            readonly property real gap: 8
            readonly property real paneWidth: view.split && !stacked ? (width - gap) / 2 : width
            readonly property real paneHeight: view.split && stacked ? (height - gap) / 2 : height
            readonly property bool sideFirst: view.split
                && (stacked || Qt.application.layoutDirection !== Qt.RightToLeft)

            Item {
                id: sidePane
                objectName: "sidePane"
                visible: view.split
                x: photoArea.stacked || photoArea.sideFirst ? 0 : photoArea.paneWidth + photoArea.gap
                y: 0
                width: photoArea.paneWidth
                height: photoArea.paneHeight
                Image {
                    id: sidePhoto
                    objectName: "sidePhoto"
                    anchors.fill: parent
                    Accessible.role: Accessible.Graphic
                    Accessible.name: {
                        const language = translator.language
                        return backend.sideLabel
                    }
                    fillMode: Image.PreserveAspectFit
                    cache: false
                    source: view.split ? "image://photos/side/" + backend.sideRevision : ""
                }
                BusyIndicator {
                    anchors.centerIn: parent
                    running: view.split && backend.sideLoading
                    visible: running
                }
                PaneLabel {
                    objectName: "sideLabel"
                    // Translated in C++: read again when the language changes.
                    text: {
                        const language = translator.language
                        return backend.sideLabel
                    }
                }
            }

            PaneLabel {
                objectName: "editLabel"
                visible: view.split
                maximumWidth: preview.width - 12
                x: Qt.application.layoutDirection === Qt.RightToLeft ? preview.x + preview.width - width - 6
                                                                      : preview.x + 6
                y: preview.y + 6
                z: 2
                text: view.original ? qsTr("Original") : qsTr("Edit")
            }

            Image {
                id: preview
                objectName: "fittedPhoto"
                x: !view.split ? 0 : photoArea.stacked ? 0 : photoArea.sideFirst ? photoArea.paneWidth + photoArea.gap : 0
                y: view.split && photoArea.stacked ? photoArea.paneHeight + photoArea.gap : 0
                width: photoArea.paneWidth
                height: photoArea.paneHeight
                visible: (view.hasPhoto || backend.offlinePreviewReady) && !detailViewport.visible
                fillMode: Image.PreserveAspectFit
                cache: false
                source: (view.hasPhoto || backend.offlinePreviewReady)
                    ? "image://photos/" + (view.hasPhoto && view.original ? "original/" + backend.selected + "/" + backend.revision
                    : (view.hasPhoto && view.cropping ? "crop/" : "edit/") + backend.revision) : ""
            }

            MouseArea {
                id: neutralPicker
                objectName: "neutralPicker"
                // Over the photo as painted, so the fractions are of the photo, not its margins.
                x: preview.x + (preview.width - preview.paintedWidth) / 2
                y: preview.y + (preview.height - preview.paintedHeight) / 2
                width: preview.paintedWidth
                height: preview.paintedHeight
                z: 1
                // Only over the edited photo: the original view is uncropped and unrotated.
                visible: view.picking && !view.original && preview.visible && preview.status === Image.Ready
                cursorShape: Qt.CrossCursor
                onClicked: function(mouse) {
                    if (width > 0 && height > 0)
                        view.picked(mouse.x / width, mouse.y / height)
                }
            }

            Flickable {
                id: detailViewport
                objectName: "detailViewport"
                anchors.fill: parent
                visible: view.wantsDetail && backend.detailReady
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                contentWidth: Math.max(width, detailPhoto.width)
                contentHeight: Math.max(height, detailPhoto.height)
                ScrollBar.horizontal: ScrollBar {}
                ScrollBar.vertical: ScrollBar {}

                onVisibleChanged: if (visible) Qt.callLater(centerPhoto)

                function centerPhoto() {
                    if (!visible)
                        return
                    contentX = (contentWidth - width) / 2
                    contentY = (contentHeight - height) / 2
                }

                Image {
                    id: detailPhoto
                    objectName: "detailPhoto"
                    x: (detailViewport.contentWidth - width) / 2
                    y: (detailViewport.contentHeight - height) / 2
                    width: implicitWidth / view.pixelRatio
                    height: implicitHeight / view.pixelRatio
                    cache: false
                    source: detailViewport.visible
                        ? "image://photos/detail/" + backend.revision + "/" + view.original : ""
                    onStatusChanged: if (status === Image.Ready) Qt.callLater(detailViewport.centerPhoto)
                }
            }

            ColumnLayout {
                anchors.centerIn: parent
                width: Math.min(320, parent.width)
                visible: !view.hasSelection && !backend.busy && !backend.catalogLoadError
                spacing: 12
                Label {
                    Layout.fillWidth: true
                    text: qsTr("Open a photo to start editing")
                    font.pixelSize: 21
                    wrapMode: Text.Wrap
                    horizontalAlignment: Text.AlignHCenter
                }
                Label {
                    Layout.fillWidth: true
                    text: qsTr("Drop photos here or choose files to import.")
                    opacity: 0.8
                    wrapMode: Text.Wrap
                    horizontalAlignment: Text.AlignHCenter
                }
                ActionButton {
                    Layout.alignment: Qt.AlignHCenter
                    text: qsTr("Import photos")
                    highlighted: true
                    enabled: !backend.busy
                    onClicked: view.importPhotos()
                }
            }

            ColumnLayout {
                anchors.centerIn: parent
                width: Math.min(380, parent.width)
                visible: view.hasSelection && !view.hasPhoto && !backend.sourceMissing
                Label {
                    Layout.fillWidth: true
                    text: qsTr("Loading the photo…")
                    wrapMode: Text.Wrap
                    horizontalAlignment: Text.AlignHCenter
                }

            }

            DropArea {
                anchors.fill: parent
                enabled: view.canImport
                onDropped: function(drop) {
                    if (drop.hasUrls) {
                        backend.importPhotos(drop.urls)
                        drop.acceptProposedAction()
                    }
                }
                Rectangle {
                    anchors.fill: parent
                    visible: parent.containsDrag
                    color: "transparent"
                    border.color: theme.accent
                    border.width: 2
                    radius: theme.radius
                }
            }
            CropOverlay {
                id: cropOverlay
                objectName: "cropOverlay"
                anchors.centerIn: preview
                width: preview.paintedWidth
                height: preview.paintedHeight
                visible: view.cropping
            }
        }

        Label {
            Layout.fillWidth: true
            visible: view.cropping
            wrapMode: Text.Wrap
            text: qsTr("Drag on the photo to select the area to keep.")
        }

        Flow {
            Layout.fillWidth: true
            visible: view.cropping
            spacing: 6
            ActionButton {
                text: qsTr("Apply crop")
                highlighted: true
                enabled: cropOverlay.selection.width > 0 && cropOverlay.selection.height > 0
                onClicked: view.applyCrop()
            }
            ActionButton {
                text: qsTr("Clear crop")
                onClicked: cropOverlay.selection = Qt.rect(0, 0, 1, 1)
            }
            ActionButton { text: qsTr("Cancel"); onClicked: view.cancelCrop() }
        }

        Label {
            Layout.fillWidth: true
            visible: view.wantsDetail && !backend.detailReady
            wrapMode: Text.Wrap
            text: backend.detailFailed ? qsTr("Full-resolution view unavailable.")
                                        : qsTr("Loading the photo…")
        }

        SourceBanner { Layout.fillWidth: true }

        RowLayout {
            visible: view.hasSelection && !view.cropping
            Layout.fillWidth: true
            Label {
                Layout.fillWidth: true
                text: backend.name
                textFormat: Text.PlainText
                elide: Text.ElideMiddle
                font.weight: Font.DemiBold
            }
            Label {
                opacity: 0.75
                visible: parent.width > 365
                text: {
                    const language = translator.language
                    return qsTr("%1 × %2").arg(backend.dimensions.width.toLocaleString(Qt.locale(), 'f', 0))
                                           .arg(backend.dimensions.height.toLocaleString(Qt.locale(), 'f', 0))
                }
            }
            ActionButton {
                objectName: "detailZoom"
                enabled: view.hasPhoto
                text: view.actualPixels ? qsTr("Fit") : qsTr("1:1")
                Accessible.name: view.actualPixels ? qsTr("Fit photo to view") : qsTr("Show actual pixels")
                onClicked: view.toggleActualPixels()
            }
            ActionButton {
                objectName: "compare"
                enabled: view.hasPhoto
                text: view.original ? qsTr("Show edit") : qsTr("Show original")
                onClicked: view.toggleOriginal()
            }
        }

        // The side pane's buttons (issue #16), on their own row that wraps, so the photo's row keeps
        // its width beside the adjustment panel in a narrow window.
        Flow {
            objectName: "sidePaneButtons"
            visible: view.hasSelection && !view.cropping
            Layout.fillWidth: true
            spacing: 6
            ActionButton {
                objectName: "beforeAfter"
                enabled: view.hasPhoto
                highlighted: backend.sideView === 1
                text: qsTr("Before/after")
                Accessible.name: backend.sideView === 1 ? qsTr("Hide before and after") : qsTr("Show before and after side by side")
                onClicked: backend.toggleSideView(1)
            }
            ActionButton {
                objectName: "referenceView"
                enabled: view.hasPhoto && backend.referenceKey !== "" && backend.referenceKey !== backend.photoKey
                highlighted: backend.sideView === 2
                text: qsTr("Reference")
                Accessible.name: backend.sideView === 2 ? qsTr("Hide the reference photo") : qsTr("Show the reference photo beside")
                onClicked: backend.toggleSideView(2)
            }
            ActionButton {
                objectName: "pinReference"
                enabled: view.hasPhoto
                text: backend.referenceKey !== "" && backend.referenceKey === backend.photoKey
                      ? qsTr("Unpin reference") : qsTr("Pin as reference")
                Accessible.description: qsTr("Keeps this photo beside the others you edit, for matching")
                onClicked: backend.pinReference()
            }
        }
    }
}
