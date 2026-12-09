import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

ApplicationWindow {
    id: win
    width: 1160
    height: 760
    minimumWidth: 680
    minimumHeight: 540
    visible: true
    title: "Photo Lab"
    color: theme.background
    Material.theme: theme.light ? Material.Light : Material.Dark
    Material.accent: theme.accent
    Material.background: theme.background
    Material.foreground: theme.foreground

    readonly property color panel: Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.05))
    readonly property color line: Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.18))
    readonly property bool hasPhoto: backend.selected >= 0
    readonly property bool rightToLeft: Qt.application.layoutDirection === Qt.RightToLeft
    readonly property bool compact: height < 660
    property bool original: false
    property int statusCode: 0
    property string pickerError: ""
    property bool discardConfirmed: false

    component ActionButton: Button {
        id: action
        Material.roundedScale: theme.radius
        padding: 10
        topInset: 5
        bottomInset: 5
        background: Rectangle {
            radius: theme.radius
            border.color: action.activeFocus ? theme.accent : win.line
            color: action.enabled && action.highlighted ? theme.accent
                : action.hovered || action.pressed ? win.line : win.panel
        }
        contentItem: Label {
            text: action.text
            color: action.highlighted && action.enabled ? theme.accentForeground : theme.foreground
            opacity: action.enabled ? 1 : 0.5
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }
    }

    Connections {
        target: backend
        function onStatusChanged(code) {
            win.statusCode = code
            win.pickerError = ""
        }
        function onPickerFailed(message) { win.pickerError = message }
    }
    function importPhotos() { backend.openPicker() }
    function exportPhoto() { backend.exportCurrent() }

    onClosing: function(event) {
        if (backend.dirty && !discardConfirmed) {
            event.accepted = false
            discard.open()
        }
    }

    Shortcut { sequence: "Ctrl+O"; enabled: !backend.busy; onActivated: win.importPhotos() }
    Shortcut { sequence: "Ctrl+S"; enabled: win.hasPhoto && !backend.busy; onActivated: win.exportPhoto() }
    Shortcut { sequence: "Space"; enabled: win.hasPhoto && !help.opened && !discard.opened; onActivated: win.original = !win.original }
    Shortcut { sequence: "Ctrl+Z"; enabled: backend.canUndo; onActivated: backend.undo() }
    Shortcut { sequence: "Ctrl+Shift+Z"; enabled: backend.canRedo; onActivated: backend.redo() }
    Shortcut { sequence: "Ctrl+R"; enabled: win.hasPhoto; onActivated: backend.rotate() }
    Shortcut { sequence: "?"; onActivated: help.open() }
    Shortcut { sequence: "Q"; onActivated: win.close() }

    Item {
        anchors.fill: parent
        LayoutMirroring.enabled: win.rightToLeft
        LayoutMirroring.childrenInherit: true

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: win.compact ? 14 : 20
            spacing: win.compact ? 8 : 12

            RowLayout {
                Layout.fillWidth: true
                spacing: 12
                Label { text: "Photo Lab"; font.pixelSize: 25; font.weight: Font.DemiBold }
                Item { Layout.fillWidth: true }
                ActionButton { text: qsTr("Import"); enabled: !backend.busy; onClicked: win.importPhotos() }
                ActionButton { text: qsTr("Shortcuts"); onClicked: help.open() }
                ActionButton {
                    text: qsTr("Export")
                    highlighted: true
                    enabled: win.hasPhoto && !backend.busy
                    onClicked: win.exportPhoto()
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 14

                Rectangle {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    radius: theme.radius
                    border.color: win.line
                    color: win.panel

                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: 16
                        spacing: 12

                        Item {
                            Layout.fillWidth: true
                            Layout.fillHeight: true

                            Image {
                                anchors.fill: parent
                                visible: win.hasPhoto
                                fillMode: Image.PreserveAspectFit
                                cache: false
                                source: win.hasPhoto ? "image://photos/" + (win.original ? "original/" + backend.selected : "edit/" + backend.revision) : ""
                            }

                            ColumnLayout {
                                anchors.centerIn: parent
                                width: Math.min(320, parent.width)
                                visible: !win.hasPhoto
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
                                    onClicked: win.importPhotos()
                                }
                            }

                            DropArea {
                                anchors.fill: parent
                                enabled: !backend.busy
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
                        }

                        RowLayout {
                            visible: win.hasPhoto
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
                                objectName: "compare"
                                text: win.original ? qsTr("Show edit") : qsTr("Show original")
                                onClicked: win.original = !win.original
                            }
                        }
                    }
                }

                Rectangle {
                    Layout.preferredWidth: win.width < 820 ? 225 : 272
                    Layout.fillHeight: true
                    radius: theme.radius
                    border.color: win.line
                    color: win.panel

                    ScrollView {
                        anchors.fill: parent
                        anchors.margins: win.compact ? 10 : 14
                        contentWidth: availableWidth
                        clip: true

                        ColumnLayout {
                            width: parent.width
                            spacing: win.compact ? 2 : 4
                            Label { text: qsTr("Develop"); font.pixelSize: 21; font.weight: Font.DemiBold }
                            Label { text: qsTr("Histogram"); opacity: 0.8 }
                            Rectangle {
                                Layout.fillWidth: true
                                Layout.preferredHeight: win.compact ? 40 : 58
                                color: theme.background
                                radius: theme.radius
                                Canvas {
                                    id: graph
                                    anchors.fill: parent
                                    anchors.margins: 5
                                    property var bins: backend.histogram
                                    property color ink: theme.accent
                                    onBinsChanged: requestPaint()
                                    onInkChanged: requestPaint()
                                    onWidthChanged: requestPaint()
                                    onHeightChanged: requestPaint()
                                    onPaint: {
                                        const ctx = getContext("2d")
                                        ctx.clearRect(0, 0, width, height)
                                        ctx.fillStyle = ink
                                        const barWidth = width / bins.length
                                        for (let i = 0; i < bins.length; ++i) {
                                            const barHeight = Math.sqrt(bins[i]) * height
                                            ctx.fillRect(i * barWidth, height - barHeight, Math.max(1, barWidth - 1), barHeight)
                                        }
                                    }
                                }
                            }

                            Repeater {
                                model: [qsTr("Exposure"), qsTr("Contrast"), qsTr("Highlights"), qsTr("Shadows"), qsTr("Saturation"), qsTr("Warmth")]
                                delegate: ColumnLayout {
                                    id: adjustment
                                    required property int index
                                    required property string modelData
                                    Layout.fillWidth: true
                                    spacing: 0
                                    RowLayout {
                                        Layout.fillWidth: true
                                        Label { Layout.fillWidth: true; text: adjustment.modelData }
                                        Label {
                                            opacity: 0.8
                                            text: {
                                                const language = translator.language
                                                const value = backend.values[adjustment.index]
                                                const locale = Qt.locale()
                                                return adjustment.index === 0
                                                    ? qsTr("%1 EV").arg((value / 100).toLocaleString(locale, 'f', 2))
                                                    : value.toLocaleString(locale, 'f', 0)
                                            }
                                        }
                                    }
                                    Slider {
                                        Layout.fillWidth: true
                                        Layout.preferredHeight: win.compact ? 18 : 26
                                        from: adjustment.index === 0 ? -300 : -100
                                        to: -from
                                        stepSize: adjustment.index === 0 ? 5 : 1
                                        value: backend.values[adjustment.index]
                                        enabled: win.hasPhoto
                                        Accessible.name: adjustment.modelData
                                        onMoved: {
                                            backend.adjust(adjustment.index, value)
                                            if (!pressed)
                                                backend.finishAdjustment()
                                        }
                                        onPressedChanged: if (!pressed) backend.finishAdjustment()
                                    }
                                }
                            }
                            RowLayout {
                                ActionButton { text: qsTr("Rotate"); enabled: win.hasPhoto; onClicked: backend.rotate() }
                                ActionButton { text: qsTr("Reset"); enabled: win.hasPhoto; onClicked: backend.reset() }
                            }
                        }
                    }
                }
            }

            ListView {
                id: strip
                Layout.fillWidth: true
                Layout.preferredHeight: 81
                visible: win.hasPhoto
                orientation: ListView.Horizontal
                spacing: 8
                clip: true
                model: backend.photos
                currentIndex: backend.selected
                delegate: Button {
                    id: tile
                    required property int index
                    required property string modelData
                    width: 105
                    height: 77
                    Accessible.name: modelData
                    onClicked: {
                        backend.select(index)
                        win.original = false
                    }
                    background: Rectangle {
                        radius: theme.radius
                        color: win.panel
                        border.color: backend.selected === tile.index ? theme.accent : win.line
                        border.width: backend.selected === tile.index ? 2 : 1
                    }
                    contentItem: ColumnLayout {
                        spacing: 2
                        Image {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 42
                            source: "image://photos/thumb/" + tile.index
                            fillMode: Image.PreserveAspectCrop
                            clip: true
                        }
                        Label {
                            Layout.fillWidth: true
                            text: tile.modelData
                            textFormat: Text.PlainText
                            elide: Text.ElideMiddle
                            font.pixelSize: 11
                        }
                    }
                }
            }

            Label {
                Layout.fillWidth: true
                elide: Text.ElideRight
                textFormat: Text.PlainText
                opacity: 0.8
                visible: text.length > 0
                text: backend.busy ? qsTr("Processing photos…") : win.pickerError || [
                    "", qsTr("No new photos to import."), qsTr("Some files could not be opened."),
                    qsTr("Choose a different filename to protect the original."),
                    qsTr("Photo exported."), qsTr("Export failed. Choose a writable JPEG or PNG destination."),
                    qsTr("The selected photo changed. Open Export again.")
                ][win.statusCode]
            }
        }
    }

    component AppDialog: Dialog {
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        Overlay.modal: Rectangle { color: "#88000000" }
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: win.line
            radius: theme.radius
        }
    }

    AppDialog {
        id: help
        objectName: "help"
        title: qsTr("Keyboard shortcuts")
        implicitWidth: 370
        footer: DialogButtonBox {
            alignment: Qt.AlignRight
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true
            ActionButton { text: qsTr("Close"); onClicked: help.close() }
        }
        contentItem: ColumnLayout {
            implicitWidth: 330
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true
            Repeater {
                model: [
                    [qsTr("Import photos"), "Ctrl+O"], [qsTr("Export photo"), "Ctrl+S"],
                    [qsTr("Compare with original"), "Space"], [qsTr("Undo"), "Ctrl+Z"],
                    [qsTr("Redo"), "Ctrl+Shift+Z"], [qsTr("Rotate"), "Ctrl+R"],
                    [qsTr("Quit"), "Q"], [qsTr("Keyboard shortcuts"), "?"]
                ]
                delegate: RowLayout {
                    required property var modelData
                    Label { Layout.fillWidth: true; text: parent.modelData[0] }
                    Label { text: parent.modelData[1]; color: theme.accent }
                }
            }
        }
    }

    AppDialog {
        id: discard
        implicitWidth: 360
        title: qsTr("Discard unexported edits?")
        footer: DialogButtonBox {
            alignment: Qt.AlignRight
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true
            ActionButton {
                text: qsTr("Discard")
                onClicked: {
                    discard.close()
                    win.discardConfirmed = true
                    win.close()
                }
            }
            ActionButton { text: qsTr("Cancel"); onClicked: discard.close() }
        }
        contentItem: Label {
            wrapMode: Text.Wrap
            LayoutMirroring.enabled: win.rightToLeft
            text: qsTr("Your edits are kept for this session. Export any photos you want to keep before quitting.")
        }
    }
}
