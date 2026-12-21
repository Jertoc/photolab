import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The detail view's side panel: Develop, Color, and Effects tabs (Effects with Detail below), with the histogram,
// the adjustment sliders, and the crop, reset, and rotate actions; the Masks tab; the Info tab
// with the photo's metadata; and the History tab with snapshots and undo history.
Rectangle {
    id: panel
    property bool canEdit: false
    property bool cropping: false
    property bool compact: false
    property bool pickingNeutral: false
    property bool neutralTooDark: false
    // Sampling a color (issue #14), and why the last sample added nothing: 1 too gray, 2 already four.
    property bool pickingColor: false
    property int colorRefused: 0
    // The clipping overlay on the photo (issue #20), kept by the window.
    property bool showClipping: false
    // The histogram's mode: 0 luminance, 1 RGB, 2 vectorscope.
    property int scopeChoice: 0
    // The scopes, read from the backend once a burst of edits pauses (a slider drag refreshes the
    // preview many times a second), since each read builds the whole map.
    property var scopeReading: ({})
    Component.onCompleted: scopeReading = backend.scopes
    readonly property int scopeRevision: backend.revision
    onScopeRevisionChanged: scopeDelay.restart()
    Timer {
        id: scopeDelay
        interval: 80
        onTriggered: panel.scopeReading = backend.scopes
    }
    // The Masks tab (issue #22), after Effects.
    readonly property bool showingMasks: effectTabs.currentIndex === 3
    // The chosen mask, whose handles the photo shows while the Masks tab does, and its overlay (O),
    // kept by the window.
    readonly property alias chosenMask: maskPanel.chosen
    // Its chosen part (slice 4), whose handles show, and which painting and picking go to.
    readonly property alias chosenMaskPart: maskPanel.chosenPart
    // The brush (issue #22, slice 2) while a brush mask is chosen.
    readonly property alias brushChosen: maskPanel.brushChosen
    readonly property alias brushRadius: maskPanel.brushRadius
    readonly property alias brushFeather: maskPanel.brushFeather
    readonly property alias brushFlow: maskPanel.brushFlow
    readonly property alias brushErase: maskPanel.brushErase
    function resizeBrush(larger) { maskPanel.resizeBrush(larger) }
    // Select object's box tool (issue #23 slice 4), drawn on the photo.
    readonly property alias drawingBox: maskPanel.drawingBox
    readonly property alias objectBox: maskPanel.objectBox
    function moveObjectBox(box) { maskPanel.objectBox = box }
    function confirmObjectBox() { maskPanel.confirmBox() }
    function cancelObjectBox() { maskPanel.cancelBox() }
    property bool showMaskOverlay: false
    signal toggleMaskOverlay()
    // The Retouch tab (issue #24), after Masks: heal and clone spots, placed and dragged on the photo.
    readonly property bool showingRetouch: effectTabs.currentIndex === 4
    readonly property alias chosenSpot: retouchPanel.chosen
    readonly property alias spotRadius: retouchPanel.spotRadius
    readonly property bool retouchEditable: retouchPanel.editable
    function chooseSpot(index) { retouchPanel.chosen = index }
    function placeSpot(x, y) { retouchPanel.place(x, y) }
    function resizeSpot(larger) { retouchPanel.resize(larger) }
    function deleteSpot() { retouchPanel.deleteChosen() }
    property bool visualizeSpots: false
    signal toggleVisualizeSpots()
    // Lens blur's focus picker and Visualize depth (issue #25), on the Effects tab.
    property bool pickingFocus: false
    signal togglePickFocus()
    property bool visualizeDepth: false
    signal toggleVisualizeDepth()
    // Lens blur's brush painting on the photo (slice 2), -1 none, and its settings.
    readonly property int depthBrush: lensBlurPanel.brush
    readonly property real depthBrushRadius: lensBlurPanel.brushRadius
    readonly property int depthBrushFeather: lensBlurPanel.brushFeather
    readonly property int depthBrushFlow: lensBlurPanel.brushFlow
    readonly property bool depthBrushErase: lensBlurPanel.brushErase
    readonly property alias spotThreshold: retouchPanel.spotThreshold
    readonly property bool showingInfo: effectTabs.currentIndex === 5
    // The History tab: snapshots and undo history (issue #16).
    readonly property bool showingHistory: effectTabs.currentIndex === 6
    readonly property bool showingAdjustments: effectTabs.currentIndex < 3
    // The color mixer's tab (issue #14).
    readonly property bool showingColor: effectTabs.currentIndex === 1
    // The Effects tab, with sharpening and noise reduction (issue #19) under their own heading.
    readonly property bool showingEffects: effectTabs.currentIndex === 2
    // The color mixer's ranges, in the table's order, with a swatch for each.
    readonly property var mixerColors: [
        {name: QT_TR_NOOP("Red"), swatch: theme.photo.mixerRed},
        {name: QT_TR_NOOP("Orange"), swatch: theme.photo.mixerOrange},
        {name: QT_TR_NOOP("Yellow"), swatch: theme.photo.mixerYellow},
        {name: QT_TR_NOOP("Green"), swatch: theme.photo.mixerGreen},
        {name: QT_TR_NOOP("Aqua"), swatch: theme.photo.mixerAqua},
        {name: QT_TR_NOOP("Blue"), swatch: theme.photo.mixerBlue},
        {name: QT_TR_NOOP("Purple"), swatch: theme.photo.mixerPurple},
        {name: QT_TR_NOOP("Magenta"), swatch: theme.photo.mixerMagenta}
    ]
    // Whether the Develop tab, where Pick neutral lives, is showing.
    readonly property bool showingDevelop: effectTabs.currentIndex === 0
    // The open photo's lens profile (issue #18, slice 3). Backend.lensProfile notifies with changed;
    // the match also changes when the photo's source metadata arrives, so that is read too.
    readonly property var lensProfile: {
        void backend.sourceMetadata
        return backend.lensProfile
    }
    readonly property bool editingText: metadataPanel.editingText || historyPanel.editingText || maskPanel.editingText

    // Emitted before an adjustment changes, so the window shows the edit.
    signal adjusting()
    signal startCrop()
    signal rotate(bool clockwise)
    signal togglePickNeutral()
    signal toggleSampleColor()
    // Copy and paste settings (issue #15).
    signal copySettings()
    signal pasteSettings()
    signal showPresets()
    // Metadata presets for the shown photo (issue #235).
    signal showMetadataPresets()
    signal toggleClipping()

    // Chooses the newest sampled color, as Sample color adds it.
    function chooseLastSample() { sampled.chosen = backend.sampledColors.length - 1 }

    // Develop, Color, Effects, and around again; from Info or History, back to Develop.
    function switchTab() { effectTabs.currentIndex = effectTabs.currentIndex >= 2 ? 0 : effectTabs.currentIndex + 1 }

    // One control's label, value, and slider; the label shown may be shorter than the accessible name.
    component AdjustmentSlider: ColumnLayout {
        id: adjustment
        property int control
        property string label
        property string accessibleName: label
        property color swatch: theme.surface.clear
        Layout.fillWidth: true
        spacing: 0
        RowLayout {
            Layout.fillWidth: true
            Rectangle {
                visible: adjustment.swatch.a > 0
                Layout.preferredWidth: 10
                Layout.preferredHeight: 10
                radius: width / 2
                color: adjustment.swatch
            }
            Label { Layout.fillWidth: true; text: adjustment.label }
            Label {
                objectName: "adjustmentValue" + adjustment.control
                color: theme.text.secondary
                text: {
                    const value = backend.values[adjustment.control]
                    const locale = Qt.locale()
                    // The sharpening radius is stored in tenths of a pixel from 1.0 px.
                    return adjustment.control === 0
                        ? qsTr("%1 EV").arg((value / 100).toLocaleString(locale, 'f', 2))
                        : adjustment.control === backend.sharpenRadiusControl
                        ? qsTr("%1 px").arg((1 + value / 10).toLocaleString(locale, 'f', 1))
                        : value.toLocaleString(locale, 'f', 0)
                }
            }
        }
        AppSlider {
            Layout.fillWidth: true
            Layout.preferredHeight: panel.compact ? 18 : 26
            objectName: "adjustmentSlider" + adjustment.control
            from: backend.controlMinimum(adjustment.control)
            to: backend.controlMaximum(adjustment.control)
            stepSize: adjustment.control === 0 ? 5 : 1
            value: backend.values[adjustment.control]
            enabled: panel.canEdit && !panel.cropping
            Accessible.name: adjustment.accessibleName
            onMoved: {
                panel.adjusting()
                backend.adjust(adjustment.control, value)
                if (!pressed)
                    backend.finishAdjustment()
            }
            onPressedChanged: if (!pressed) backend.finishAdjustment()
        }
    }

    component AdjustmentTab: TabButton {
        id: tab
        property int tabIndex
        checkable: false
        checked: effectTabs.currentIndex === tabIndex
        onClicked: effectTabs.currentIndex = tabIndex
        Keys.onLeftPressed: effectTabs.moveTo(tabIndex - 1)
        Keys.onRightPressed: effectTabs.moveTo(tabIndex + 1)
        Accessible.role: Accessible.PageTab
        // Two rows (the Retouch tab made seven, issue #24), each tab the same width.
        Layout.fillWidth: true
        Layout.preferredWidth: 1
        Layout.preferredHeight: panel.compact ? 30 : 36
        padding: 0
        contentItem: Label {
            text: tab.text
            color: tab.checked ? theme.accent : theme.text.primary
            // Four to a row in the narrow panel: every name a little smaller, so the longest fits.
            font.pixelSize: panel.width < 260 ? theme.fontSize.label : theme.fontSize.body
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }
        background: Rectangle {
            color: tab.hovered ? theme.surface.hover : tab.checked ? theme.surface.selected : theme.surface.clear
            radius: theme.radii.control
            border.width: tab.activeFocus ? theme.focus.width : 0
            border.color: theme.focus.ring
        }
    }

    radius: theme.radii.control
    border.color: theme.border.subtle
    color: theme.surface.panel

    ScrollView {
        anchors.fill: parent
        anchors.margins: panel.compact ? 10 : 14
        contentWidth: availableWidth
        clip: true

        ColumnLayout {
            width: parent.width
            spacing: panel.compact ? 2 : 4
            // The tabs, in two rows, four and three, since the Masks (issue #22) and Retouch (issue #24)
            // tabs made seven, too many for one row of the panel's width.
            GridLayout {
                id: effectTabs
                objectName: "adjustmentTabs"
                property int currentIndex: 0
                // As TabBar was: a page tab list, whose Left and Right keys move to the tab before or
                // after, showing it.
                function moveTo(index) {
                    if (index < 0 || index >= children.length)
                        return
                    currentIndex = index
                    children[index].forceActiveFocus(Qt.TabFocusReason)
                }
                Accessible.role: Accessible.PageTabList
                Accessible.name: qsTr("Adjustment tabs")
                Layout.fillWidth: true
                columns: 4
                rowSpacing: 0
                columnSpacing: 0

                AdjustmentTab { tabIndex: 0; text: qsTr("Develop") }
                AdjustmentTab { tabIndex: 1; objectName: "colorTab"; text: qsTr("Color") }
                AdjustmentTab { tabIndex: 2; text: qsTr("Effects") }
                AdjustmentTab { tabIndex: 3; objectName: "masksTab"; text: qsTr("Masks") }
                AdjustmentTab { tabIndex: 4; objectName: "retouchTab"; text: qsTr("Retouch") }
                AdjustmentTab { tabIndex: 5; objectName: "infoTab"; text: qsTr("Info") }
                AdjustmentTab { tabIndex: 6; objectName: "historyTab"; text: qsTr("History") }
            }
            MaskPanel {
                id: maskPanel
                objectName: "maskPanel"
                Layout.fillWidth: true
                visible: panel.showingMasks
                canEdit: panel.canEdit && !panel.cropping
                compact: panel.compact
                showOverlay: panel.showMaskOverlay
                onAdjusting: panel.adjusting()
                onToggleOverlay: panel.toggleMaskOverlay()
            }
            RetouchPanel {
                id: retouchPanel
                objectName: "retouchPanel"
                Layout.fillWidth: true
                visible: panel.showingRetouch
                canEdit: panel.canEdit && !panel.cropping
                compact: panel.compact
                visualize: panel.visualizeSpots
                onAdjusting: panel.adjusting()
                onToggleVisualize: panel.toggleVisualizeSpots()
            }
            HistoryPanel {
                id: historyPanel
                objectName: "historyPanel"
                Layout.fillWidth: true
                visible: panel.showingHistory
                canEdit: panel.canEdit && !panel.cropping
            }
            MetadataPanel {
                id: metadataPanel
                objectName: "metadataPanel"
                Layout.fillWidth: true
                visible: panel.showingInfo
                compact: panel.compact
                onShowMetadataPresets: panel.showMetadataPresets()
            }
            // The histogram, by luminance or RGB, or the vectorscope (issue #20), with the clipped
            // fractions and the overlay's toggle. All read from the preview; nothing here is exported.
            // The chosen mode names the graph, so it takes the whole row and the longest name fits.
            AppComboBox {
                id: scopeMode
                objectName: "scopeMode"
                visible: panel.showingAdjustments
                Layout.fillWidth: true
                Layout.preferredHeight: panel.compact ? 30 : 34
                model: [qsTr("Luminance"), qsTr("RGB"), qsTr("Vectorscope")]
                Accessible.name: qsTr("Histogram")
                currentIndex: panel.scopeChoice
                onActivated: function(index) { panel.scopeChoice = index }
                // A new model resets the index, which drops the binding; bring both back.
                onModelChanged: currentIndex = Qt.binding(() => panel.scopeChoice)
            }
            Rectangle {
                visible: panel.showingAdjustments
                Layout.fillWidth: true
                // The vectorscope is a square, up to the panel's width.
                Layout.preferredHeight: panel.scopeChoice === 2 ? Math.min(width, panel.compact ? 120 : 160)
                                                                    : panel.compact ? 40 : 58
                color: theme.surface.sunken
                radius: theme.radii.control
                Canvas {
                    id: graph
                    objectName: "scopeGraph"
                    anchors.fill: parent
                    anchors.margins: 5
                    property int mode: panel.scopeChoice
                    Accessible.role: Accessible.Graphic
                    Accessible.name: [qsTr("Luminance"), qsTr("RGB"), qsTr("Vectorscope")][mode] ?? ""
                    property var bins: backend.histogram
                    property var scopes: panel.scopeReading
                    property color ink: theme.accent
                    property color line: theme.text.primary
                    onModeChanged: requestPaint()
                    onBinsChanged: requestPaint()
                    onScopesChanged: requestPaint()
                    onInkChanged: requestPaint()
                    onWidthChanged: requestPaint()
                    onHeightChanged: requestPaint()
                    onPaint: {
                        const ctx = getContext("2d")
                        ctx.clearRect(0, 0, width, height)
                        ctx.globalCompositeOperation = "source-over"
                        ctx.globalAlpha = 1
                        if (mode === 0) {
                            ctx.fillStyle = ink
                            const barWidth = width / bins.length
                            for (let i = 0; i < bins.length; ++i) {
                                const barHeight = Math.sqrt(bins[i]) * height
                                ctx.fillRect(i * barWidth, height - barHeight, Math.max(1, barWidth - 1), barHeight)
                            }
                        } else if (mode === 1) {
                            // The three channels drawn lighter over each other, so overlaps read white.
                            ctx.globalCompositeOperation = "lighter"
                            const channels = [[scopes.red, theme.photo.scopeRed], [scopes.green, theme.photo.scopeGreen],
                                              [scopes.blue, theme.photo.scopeBlue]]
                            for (const [values, color] of channels) {
                                if (!values?.length)
                                    continue
                                ctx.fillStyle = color
                                ctx.beginPath()
                                ctx.moveTo(0, height)
                                for (let i = 0; i < values.length; ++i)
                                    ctx.lineTo((i + 0.5) * width / values.length, height - Math.sqrt(values[i]) * height)
                                ctx.lineTo(width, height)
                                ctx.closePath()
                                ctx.fill()
                            }
                        } else {
                            // A square in the middle, with its center and axes; each cell's brightness
                            // follows how many pixels share its color.
                            const cells = scopes.vectorscope || []
                            const side = Math.round(Math.sqrt(cells.length))
                            const size = Math.min(width, height)
                            const left = (width - size) / 2, top = (height - size) / 2
                            ctx.strokeStyle = line
                            ctx.globalAlpha = 0.25
                            ctx.beginPath()
                            ctx.arc(left + size / 2, top + size / 2, size / 2, 0, 2 * Math.PI)
                            ctx.moveTo(left + size / 2, top)
                            ctx.lineTo(left + size / 2, top + size)
                            ctx.moveTo(left, top + size / 2)
                            ctx.lineTo(left + size, top + size / 2)
                            ctx.stroke()
                            ctx.fillStyle = ink
                            const cell = size / Math.max(1, side)
                            for (let i = 0; i < cells.length; ++i) {
                                if (cells[i] <= 0)
                                    continue
                                ctx.globalAlpha = Math.min(1, 0.25 + Math.sqrt(cells[i]))
                                ctx.fillRect(left + (i % side) * cell, top + Math.floor(i / side) * cell,
                                             Math.max(1, cell), Math.max(1, cell))
                            }
                            ctx.globalAlpha = 1
                        }
                    }
                }
            }
            RowLayout {
                visible: panel.showingAdjustments
                Layout.fillWidth: true
                spacing: 6
                ActionButton {
                    objectName: "showClipping"
                    Layout.preferredHeight: panel.compact ? 32 : 38
                    horizontalPadding: 8
                    checkable: true
                    checked: panel.showClipping
                    highlighted: checked
                    enabled: panel.canEdit && !panel.cropping
                    text: qsTr("Clipping")
                    Accessible.name: qsTr("Show clipping")
                    Accessible.description: qsTr("Marks clipped highlights in red and clipped shadows in blue on the photo. Shortcut: J.")
                    onClicked: panel.toggleClipping()
                }
                // The clipped fractions, a line each; under 0.1% that isn't none still shows as such.
                ColumnLayout {
                    id: clippingReadout
                    objectName: "clippingReadout"
                    Layout.fillWidth: true
                    spacing: 0
                    readonly property real shadows: panel.scopeReading.shadows || 0
                    readonly property real highlights: panel.scopeReading.highlights || 0
                    function percent(fraction) {
                        return fraction > 0 && fraction < 0.001 ? qsTr("<0.1%")
                            : qsTr("%1%").arg((fraction * 100).toLocaleString(Qt.locale(), 'f', 1))
                    }
                    readonly property string text: shadowsReadout.text + "\n" + highlightsReadout.text
                    Label {
                        id: shadowsReadout
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        color: theme.text.secondary
                        text: qsTr("Shadows %1").arg(clippingReadout.percent(clippingReadout.shadows))
                    }
                    Label {
                        id: highlightsReadout
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        color: theme.text.secondary
                        text: qsTr("Highlights %1").arg(clippingReadout.percent(clippingReadout.highlights))
                    }
                }
            }

            // The camera profile a RAW develops through (issue #144): the built-in color, a profile
            // for its camera from the store, or one added from a file. Names come from the profiles,
            // so they show as plain text.
            ColumnLayout {
                objectName: "cameraProfilePicker"
                // A message about adding a profile belongs to the photo it was added for.
                readonly property string forPhoto: backend.photoKey
                onForPhotoChanged: profileStatus.text = ""
                visible: effectTabs.currentIndex === 0 && backend.cameraProfileAvailable
                Layout.fillWidth: true
                spacing: 2
                Label { text: qsTr("Camera profile"); color: theme.text.secondary }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 4
                    AppComboBox {
                        id: profileChoice
                        objectName: "cameraProfileChoice"
                        Layout.fillWidth: true
                        Layout.preferredHeight: panel.compact ? 34 : 40
                        textRole: "name"
                        valueRole: "id"
                        enabled: panel.canEdit && !panel.cropping
                        Accessible.name: qsTr("Camera profile")
                        Accessible.description: qsTr("In the open list, press Delete to remove the highlighted profile from Photo Lab.")
                        // Copies of the backend's values that change only when they do, so a slider's
                        // every step doesn't rebuild the list (and close an open popup).
                        readonly property string forCamera: backend.photoCamera
                        readonly property string chosenId: backend.cameraProfileId
                        readonly property string chosenName: backend.cameraProfileName
                        // The built-in color; ICC profiles and the DCPs for this camera; then the
                        // DCPs for other cameras, named with theirs, since LibRaw and Adobe sometimes
                        // name a camera differently; and a chosen profile no longer in the store.
                        model: {
                            const camera = forCamera
                            const list = [{id: "", name: qsTr("Built-in camera color")}]
                            const others = []
                            for (const profile of backend.cameraProfiles) {
                                if (profile.kind === "icc" || !camera || !profile.camera
                                        || backend.sameCamera(profile.camera, camera))
                                    list.push({id: profile.id, name: profile.name, stored: profile.name})
                                else
                                    others.push({id: profile.id, name: qsTr("%1 (for %2)").arg(profile.name).arg(profile.camera), stored: profile.name})
                            }
                            const all = list.concat(others)
                            if (chosenId && !all.some(profile => profile.id === chosenId))
                                all.push({id: chosenId, name: qsTr("%1 (missing)").arg(chosenName)})
                            return all
                        }
                        currentIndex: Math.max(0, model.findIndex(profile => profile.id === chosenId))
                        delegate: AppItemDelegate {
                            required property var modelData
                            required property int index
                            width: ListView.view ? ListView.view.width : implicitWidth
                            highlighted: profileChoice.highlightedIndex === index
                            contentItem: RowLayout {
                                spacing: 0
                                Label {
                                    Layout.fillWidth: true
                                    text: modelData.name
                                    textFormat: Text.PlainText
                                    elide: Text.ElideRight
                                    verticalAlignment: Text.AlignVCenter
                                }
                                // Stored entries can be taken out of the store, after asking.
                                IconButton {
                                    objectName: "removeCameraProfile-" + modelData.id
                                    visible: !!modelData.stored
                                    iconName: "close"
                                    focusPolicy: Qt.NoFocus
                                    Accessible.name: qsTr("Remove the camera profile “%1”").arg(modelData.stored)
                                    onClicked: {
                                        profileChoice.popup.close()
                                        removeFromStore.ask("profile", modelData.id, modelData.stored)
                                    }
                                }
                            }
                        }
                        // Delete, in the open list, offers to remove the highlighted stored entry.
                        Keys.onDeletePressed: function(event) {
                            const entry = popup.visible ? model[highlightedIndex] : undefined
                            if (entry && entry.stored) {
                                popup.close()
                                removeFromStore.ask("profile", entry.id, entry.stored)
                            } else {
                                event.accepted = false
                            }
                        }
                        onActivated: function(index) {
                            panel.adjusting()
                            profileStatus.text = ""
                            // A refused choice (the profile left the store meanwhile) shows the one kept.
                            if (!backend.setCameraProfile(model[index].id))
                                currentIndex = Qt.binding(() => Math.max(0, model.findIndex(profile => profile.id === chosenId)))
                        }
                    }
                    ActionButton {
                        objectName: "addCameraProfile"
                        Layout.preferredHeight: panel.compact ? 34 : 40
                        horizontalPadding: 8
                        text: qsTr("Add…")
                        enabled: panel.canEdit && !panel.cropping && !backend.addingCameraProfile
                        Accessible.name: qsTr("Add camera profile")
                        Accessible.description: qsTr("Adds a DNG camera profile (.dcp) or an ICC profile from a file.")
                        onClicked: {
                            profileStatus.text = ""
                            backend.addCameraProfile()
                        }
                    }
                }
                Label {
                    id: profileStatus
                    objectName: "cameraProfileStatus"
                    Layout.fillWidth: true
                    visible: text.length > 0
                    wrapMode: Text.Wrap
                    textFormat: Text.PlainText
                    color: theme.text.secondary
                }
                Connections {
                    target: backend
                    function onCameraProfileAdded(result, name, camera, chosen) {
                        profileStatus.text = [
                            chosen || !camera || backend.sameCamera(camera, backend.photoCamera)
                                ? qsTr("Added “%1”.").arg(name)
                                : qsTr("Added “%1”. It's for the %2, so it isn't offered for this photo.").arg(name).arg(camera),
                            qsTr("That file isn't a camera profile. Choose a DNG camera profile (.dcp) or an ICC profile."),
                            qsTr("That camera profile is damaged."),
                            qsTr("Photo Lab develops only through three-color DNG camera profiles and RGB ICC profiles."),
                            qsTr("The profile couldn't be saved in Photo Lab's data folder.")
                        ][result] || ""
                    }
                }
            }
            Repeater {
                // English labels from the adjustment table, in control order.
                model: panel.showingDevelop ? backend.controlLabels.slice(0, backend.firstColorControl) : []
                delegate: AdjustmentSlider {
                    required property int index
                    required property string modelData
                    control: index
                    label: qsTranslate("Adjustments", modelData)
                }
            }
            Repeater {
                // The Effects tab in the panel's order, each refinement under the control it refines
                // (issue #21), up to Glow: its style is a menu, below.
                model: panel.showingEffects
                    ? backend.effectPanelControls.slice(0, backend.effectPanelControls.indexOf(backend.glowStyleControl))
                    : []
                delegate: AdjustmentSlider {
                    required property int modelData
                    control: modelData
                    label: qsTranslate("Adjustments", backend.controlLabels[modelData])
                }
            }
            // Glow's style (issue #21): how the glow looks, while Glow sets how much of it.
            ColumnLayout {
                visible: panel.showingEffects
                Layout.fillWidth: true
                spacing: 2
                Label { text: qsTranslate("Adjustments", backend.controlLabels[backend.glowStyleControl]); color: theme.text.secondary }
                AppComboBox {
                    id: glowStyle
                    objectName: "glowStyle"
                    Layout.fillWidth: true
                    Layout.preferredHeight: panel.compact ? 34 : 40
                    // In the GlowStyle values' order.
                    model: [qsTr("Glow"), qsTr("Bloom"), qsTr("Halation"), qsTr("Diffusion")]
                    currentIndex: backend.values[backend.glowStyleControl]
                    enabled: panel.canEdit && !panel.cropping
                    Accessible.name: qsTranslate("Adjustments", backend.controlLabels[backend.glowStyleControl])
                    Accessible.description: [
                        qsTr("Blurs the highlights into their surroundings."),
                        qsTr("Spreads a broad, soft halo from the bright areas."),
                        qsTr("Puts a narrow red-orange fringe around strong highlights, as on film."),
                        qsTr("Blends in a blur of the whole photo, softening contrast and lifting the shadows.")
                    ][currentIndex] ?? ""
                    onActivated: function(index) {
                        // Keep the menu bound to the edit, so undo and reset move it too. Qt's own
                        // change on activation keeps the binding (the UI test drives it by key and
                        // click); binding again guards against anything that assigned it.
                        currentIndex = Qt.binding(() => backend.values[backend.glowStyleControl])
                        if (index === backend.values[backend.glowStyleControl])
                            return
                        panel.adjusting()
                        backend.adjust(backend.glowStyleControl, index)
                        backend.finishAdjustment()
                    }
                }
            }
            Repeater {
                model: panel.showingEffects
                    ? backend.effectPanelControls.slice(backend.effectPanelControls.indexOf(backend.glowStyleControl) + 1)
                    : []
                delegate: AdjustmentSlider {
                    required property int modelData
                    control: modelData
                    label: qsTranslate("Adjustments", backend.controlLabels[modelData])
                }
            }
            // Lens blur (issue #25), under the effects, above Detail.
            LensBlurPanel {
                id: lensBlurPanel
                objectName: "lensBlurPanel"
                Layout.fillWidth: true
                visible: panel.showingEffects
                canEdit: panel.canEdit && !panel.cropping
                compact: panel.compact
                pickingFocus: panel.pickingFocus
                visualize: panel.visualizeDepth
                onAdjusting: panel.adjusting()
                onTogglePickFocus: panel.togglePickFocus()
                onToggleVisualize: panel.toggleVisualizeDepth()
            }
            // Lens corrections (issue #18), under the Develop sliders, since six tabs don't fit the panel.
            Label {
                objectName: "lensHeading"
                Layout.topMargin: panel.compact ? 4 : 8
                visible: panel.showingDevelop
                text: qsTr("Lens")
                color: theme.text.secondary
                Accessible.role: Accessible.Heading
            }
            // The Lensfun profile for the photo's lens, applied only when asked; the sliders below
            // then adjust on top of it.
            RowLayout {
                objectName: "lensProfileRow"
                Layout.fillWidth: true
                visible: panel.showingDevelop && (panel.lensProfile.state ?? "") !== ""
                spacing: 8
                Label {
                    objectName: "lensProfileStatus"
                    Layout.fillWidth: true
                    text: panel.lensProfile.text ?? ""
                    wrapMode: Text.Wrap
                    textFormat: Text.PlainText
                    color: theme.text.secondary
                }
                ActionButton {
                    id: lensProfileButton
                    objectName: "lensProfileButton"
                    readonly property bool removes: panel.lensProfile.state === "applied" || panel.lensProfile.state === "inert"
                    Layout.preferredHeight: panel.compact ? 34 : 40
                    horizontalPadding: 8
                    visible: removes || panel.lensProfile.state === "match"
                    text: removes ? qsTr("Remove profile") : qsTr("Apply profile")
                    enabled: panel.canEdit && !panel.cropping
                    Accessible.name: removes ? qsTr("Remove lens profile") : qsTr("Apply lens profile")
                    Accessible.description: removes
                        ? qsTr("Stops correcting the photo through its lens profile.")
                        : qsTr("Corrects the lens's distortion, color fringes, and vignetting through its profile.")
                    onClicked: {
                        panel.adjusting()
                        if (removes)
                            backend.removeLensProfile()
                        else
                            backend.applyLensProfile()
                    }
                }
            }
            Repeater {
                model: panel.showingDevelop
                    ? backend.controlLabels.slice(backend.firstLensControl, backend.firstCalibrationControl) : []
                delegate: AdjustmentSlider {
                    required property int index
                    required property string modelData
                    control: backend.firstLensControl + index
                    label: qsTranslate("Adjustments", modelData)
                }
            }
            // Detail (issue #19): sharpening and noise reduction, under the effects on their tab, since six
            // tabs don't fit the panel. Measured in the original's pixels, so the fitted photo shows them
            // only faintly.
            Label {
                objectName: "detailHeading"
                Layout.topMargin: panel.compact ? 4 : 8
                visible: panel.showingEffects
                text: qsTr("Detail")
                color: theme.text.secondary
                Accessible.role: Accessible.Heading
            }
            Repeater {
                model: panel.showingEffects ? backend.controlLabels.slice(backend.firstDetailControl, backend.firstLensControl) : []
                delegate: AdjustmentSlider {
                    required property int index
                    required property string modelData
                    control: backend.firstDetailControl + index
                    label: qsTranslate("Adjustments", modelData)
                }
            }
            Label {
                objectName: "detailHint"
                Layout.fillWidth: true
                visible: panel.showingEffects
                text: qsTr("Sharpening and noise reduction work on the full-size photo. Choose 1:1 to judge them.")
                wrapMode: Text.Wrap
                color: theme.text.secondary
            }
            // The look (issue #144, slice 4): none, or a .cube table from the store, applied before the
            // adjustments, with how much of it. Names come from the files, so they show as plain text.
            ColumnLayout {
                objectName: "lookPicker"
                // A message about adding a look belongs to the photo it was added for.
                readonly property string forPhoto: backend.photoKey
                onForPhotoChanged: lookStatus.text = ""
                visible: panel.showingColor && backend.lookAvailable
                Layout.fillWidth: true
                spacing: 2
                Label { text: qsTr("Look"); color: theme.text.secondary }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 4
                    AppComboBox {
                        id: lookChoice
                        objectName: "lookChoice"
                        Layout.fillWidth: true
                        Layout.preferredHeight: panel.compact ? 34 : 40
                        textRole: "name"
                        valueRole: "id"
                        enabled: panel.canEdit && !panel.cropping
                        Accessible.name: qsTr("Look")
                        Accessible.description: qsTr("In the open list, press Delete to remove the highlighted look from Photo Lab.")
                        // Copies that change only when their values do, so a slider doesn't rebuild
                        // the list.
                        readonly property string chosenId: backend.lookId
                        readonly property string chosenName: backend.lookName
                        model: {
                            const list = [{id: "", name: qsTr("None")}]
                            for (const look of backend.looks)
                                list.push({id: look.id, name: look.name, stored: look.name})
                            if (chosenId && !list.some(look => look.id === chosenId))
                                list.push({id: chosenId, name: qsTr("%1 (missing)").arg(chosenName)})
                            return list
                        }
                        currentIndex: Math.max(0, model.findIndex(look => look.id === chosenId))
                        delegate: AppItemDelegate {
                            required property var modelData
                            required property int index
                            width: ListView.view ? ListView.view.width : implicitWidth
                            highlighted: lookChoice.highlightedIndex === index
                            contentItem: RowLayout {
                                spacing: 0
                                Label {
                                    Layout.fillWidth: true
                                    text: modelData.name
                                    textFormat: Text.PlainText
                                    elide: Text.ElideRight
                                    verticalAlignment: Text.AlignVCenter
                                }
                                // Stored entries can be taken out of the store, after asking.
                                IconButton {
                                    objectName: "removeLook-" + modelData.id
                                    visible: !!modelData.stored
                                    iconName: "close"
                                    focusPolicy: Qt.NoFocus
                                    Accessible.name: qsTr("Remove the look “%1”").arg(modelData.stored)
                                    onClicked: {
                                        lookChoice.popup.close()
                                        removeFromStore.ask("look", modelData.id, modelData.stored)
                                    }
                                }
                            }
                        }
                        // Delete, in the open list, offers to remove the highlighted stored entry.
                        Keys.onDeletePressed: function(event) {
                            const entry = popup.visible ? model[highlightedIndex] : undefined
                            if (entry && entry.stored) {
                                popup.close()
                                removeFromStore.ask("look", entry.id, entry.stored)
                            } else {
                                event.accepted = false
                            }
                        }
                        onActivated: function(index) {
                            panel.adjusting()
                            lookStatus.text = ""
                            // A refused choice (the look left the store meanwhile) shows the one kept.
                            if (!backend.setLook(model[index].id))
                                currentIndex = Qt.binding(() => Math.max(0, model.findIndex(look => look.id === chosenId)))
                        }
                    }
                    ActionButton {
                        objectName: "addLook"
                        Layout.preferredHeight: panel.compact ? 34 : 40
                        horizontalPadding: 8
                        text: qsTr("Add…")
                        enabled: panel.canEdit && !panel.cropping && !backend.addingLook
                        Accessible.name: qsTr("Add look")
                        Accessible.description: qsTr("Adds a look from a .cube file.")
                        onClicked: {
                            lookStatus.text = ""
                            backend.addLook()
                        }
                    }
                }
                RowLayout {
                    visible: backend.lookId.length > 0
                    Layout.fillWidth: true
                    Label { Layout.fillWidth: true; text: qsTr("Amount") }
                    Label {
                        color: theme.text.secondary
                        text: backend.lookAmount.toLocaleString(Qt.locale(), 'f', 0)
                    }
                }
                AppSlider {
                    objectName: "lookAmount"
                    visible: backend.lookId.length > 0
                    Layout.fillWidth: true
                    Layout.preferredHeight: panel.compact ? 18 : 26
                    from: 1
                    to: 100
                    stepSize: 1
                    value: backend.lookAmount
                    enabled: panel.canEdit && !panel.cropping
                    Accessible.name: qsTr("Look amount")
                    onMoved: {
                        panel.adjusting()
                        backend.setLookAmount(value)
                        if (!pressed)
                            backend.finishAdjustment()
                    }
                    onPressedChanged: if (!pressed) backend.finishAdjustment()
                }
                Label {
                    id: lookStatus
                    objectName: "lookStatus"
                    Layout.fillWidth: true
                    visible: text.length > 0
                    wrapMode: Text.Wrap
                    textFormat: Text.PlainText
                    color: theme.text.secondary
                }
                Connections {
                    target: backend
                    function onLookAdded(result, name, chosen) {
                        lookStatus.text = [
                            qsTr("Added “%1”.").arg(name),
                            qsTr("That file isn't a look. Choose a .cube file."),
                            qsTr("That look is damaged."),
                            qsTr("Photo Lab takes only 3D .cube looks of up to 129 points a side."),
                            qsTr("The look couldn't be saved in Photo Lab's data folder.")
                        ][result] || ""
                    }
                }
            }
            // The color mixer (issue #14): one property, Hue, Saturation, or Luminance, for the eight
            // color ranges, in the table's order.
            RowLayout {
                id: mixer
                // The property the range sliders edit: 0 Hue, 1 Saturation, 2 Luminance.
                property int property: 0
                visible: panel.showingColor
                Layout.fillWidth: true
                spacing: 4
                Repeater {
                    model: [QT_TR_NOOP("Hue"), QT_TR_NOOP("Saturation"), QT_TR_NOOP("Luminance")]
                    delegate: ActionButton {
                        required property int index
                        required property string modelData
                        objectName: "mixerProperty" + index
                        Layout.fillWidth: true
                        Layout.preferredWidth: 1
                        Layout.preferredHeight: 34
                        horizontalPadding: 3
                        text: qsTranslate("AdjustmentPanel", modelData)
                        checkable: true
                        checked: mixer.property === index
                        onClicked: mixer.property = index
                    }
                }
            }
            Repeater {
                model: panel.showingColor ? panel.mixerColors : []
                delegate: AdjustmentSlider {
                    required property int index
                    required property var modelData
                    control: backend.firstColorControl + mixer.property * backend.mixerRanges + index
                    swatch: modelData.swatch
                    label: qsTranslate("AdjustmentPanel", modelData.name)
                    // The full name from the table, such as "Red saturation".
                    accessibleName: qsTranslate("Adjustments", backend.controlLabels[control])
                }
            }
            // Sampled colors (issue #14): chips for the ranges picked in the photo, Sample color to pick
            // another, and the chosen range's width and shifts.
            Label {
                visible: panel.showingColor
                Layout.topMargin: 6
                text: qsTr("Sampled colors")
                color: theme.text.secondary
            }
            RowLayout {
                id: sampled
                // The chip shown; Sample color chooses the one it adds (chooseLastSample).
                property int chosen: 0
                readonly property int count: backend.sampledColors.length
                readonly property var current: count > 0 ? backend.sampledColors[Math.min(chosen, count - 1)] : null
                readonly property int currentIndex: Math.min(chosen, count - 1)
                visible: panel.showingColor
                Layout.fillWidth: true
                spacing: 4
                Repeater {
                    model: backend.sampledColors
                    delegate: AbstractButton {
                        id: chip
                        required property int index
                        required property var modelData
                        objectName: "sampledColor" + index
                        Layout.preferredWidth: 30
                        Layout.preferredHeight: 30
                        checkable: true
                        checked: sampled.currentIndex === index
                        enabled: panel.canEdit && !panel.cropping
                        Accessible.name: qsTr("Sampled color %1").arg(index + 1)
                        onClicked: sampled.chosen = index
                        background: Rectangle {
                            radius: theme.radii.control
                            color: chip.modelData.color
                            border.width: chip.checked || chip.activeFocus ? 2 : 1
                            border.color: chip.checked || chip.activeFocus ? theme.accent : theme.photo.swatchBorder
                        }
                    }
                }
                ActionButton {
                    objectName: "sampleColor"
                    Layout.fillWidth: true
                    Layout.preferredHeight: 34
                    horizontalPadding: 3
                    text: qsTr("Sample color")
                    checkable: true
                    checked: panel.pickingColor
                    enabled: panel.canEdit && !panel.cropping && (sampled.count < backend.maxSampledColors || panel.pickingColor)
                    Accessible.description: sampleHint.text
                    onClicked: panel.toggleSampleColor()
                }
            }
            Label {
                id: sampleHint
                objectName: "sampleHint"
                visible: panel.showingColor && (panel.pickingColor || panel.colorRefused > 0 ||
                                                sampled.count >= backend.maxSampledColors)
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: theme.text.secondary
                text: panel.colorRefused === 1
                    ? qsTr("That point is too gray to choose colors by. Pick a more colorful area.")
                    : panel.pickingColor
                    ? qsTr("Click a color in the photo to adjust colors like it.")
                    : qsTr("Remove a sampled color to sample another; there can be %1.").arg(backend.maxSampledColors)
            }
            Repeater {
                // Width, then the Hue, Saturation, and Luminance shifts, by SampledColor field.
                model: panel.showingColor && sampled.current ? [
                    {field: 3, key: "width", name: QT_TR_NOOP("Width"), from: 5, to: 60},
                    {field: 4, key: "hueShift", name: QT_TR_NOOP("Hue"), from: -100, to: 100},
                    {field: 5, key: "saturationShift", name: QT_TR_NOOP("Saturation"), from: -100, to: 100},
                    {field: 6, key: "luminanceShift", name: QT_TR_NOOP("Luminance"), from: -100, to: 100}
                ] : []
                delegate: ColumnLayout {
                    id: sampledField
                    required property var modelData
                    readonly property string label: qsTranslate("AdjustmentPanel", modelData.name)
                    readonly property int value: sampled.current ? sampled.current[modelData.key] : 0
                    Layout.fillWidth: true
                    spacing: 0
                    RowLayout {
                        Layout.fillWidth: true
                        Label { Layout.fillWidth: true; text: sampledField.label }
                        Label {
                            color: theme.text.secondary
                            text: sampledField.value.toLocaleString(Qt.locale(), 'f', 0)
                        }
                    }
                    AppSlider {
                        objectName: "sampledSlider" + sampledField.modelData.field
                        Layout.fillWidth: true
                        Layout.preferredHeight: panel.compact ? 18 : 26
                        from: sampledField.modelData.from
                        to: sampledField.modelData.to
                        stepSize: 1
                        value: sampledField.value
                        enabled: panel.canEdit && !panel.cropping
                        Accessible.name: qsTr("Sampled color %1 %2").arg(sampled.currentIndex + 1).arg(sampledField.label)
                        onMoved: {
                            panel.adjusting()
                            backend.setSampledColor(sampled.currentIndex, sampledField.modelData.field, value)
                            if (!pressed)
                                backend.finishAdjustment()
                        }
                        onPressedChanged: if (!pressed) backend.finishAdjustment()
                    }
                }
            }
            ActionButton {
                objectName: "removeSampledColor"
                visible: panel.showingColor && sampled.current !== null
                Layout.fillWidth: true
                Layout.preferredHeight: 34
                horizontalPadding: 3
                text: qsTr("Remove sampled color")
                enabled: panel.canEdit && !panel.cropping
                onClicked: {
                    panel.adjusting()
                    backend.removeSampledColor(sampled.currentIndex)
                }
            }
            // Black and white (issue #14): the photo as gray, each range lighter or darker.
            AppCheckBox {
                id: monochrome
                objectName: "monochrome"
                visible: panel.showingColor
                Layout.topMargin: 6
                text: qsTr("Black and white")
                checked: backend.values[backend.monochromeControl] === 1
                enabled: panel.canEdit && !panel.cropping
                onToggled: {
                    panel.adjusting()
                    backend.adjust(backend.monochromeControl, checked ? 1 : 0)
                    backend.finishAdjustment()
                }
            }
            Repeater {
                model: panel.showingColor && monochrome.checked ? panel.mixerColors : []
                delegate: AdjustmentSlider {
                    required property int index
                    required property var modelData
                    // The gray levels are the rows just before Black and white.
                    control: backend.monochromeControl - backend.mixerRanges + index
                    swatch: modelData.swatch
                    label: qsTranslate("AdjustmentPanel", modelData.name)
                    accessibleName: qsTranslate("Adjustments", backend.controlLabels[control])
                }
            }
            // Color grading (issue #14): one zone's Hue, Saturation, and Luminance at a time, then how
            // the zones blend.
            Label {
                visible: panel.showingColor
                Layout.topMargin: 6
                text: qsTr("Color grading")
                color: theme.text.secondary
            }
            RowLayout {
                id: grading
                // The zone shown: 0 Shadows, 1 Midtones, 2 Highlights.
                property int zone: 0
                visible: panel.showingColor
                Layout.fillWidth: true
                spacing: 4
                Repeater {
                    model: [QT_TR_NOOP("Shadows"), QT_TR_NOOP("Midtones"), QT_TR_NOOP("Highlights")]
                    delegate: ActionButton {
                        required property int index
                        required property string modelData
                        objectName: "gradingZone" + index
                        Layout.fillWidth: true
                        Layout.preferredWidth: 1
                        Layout.preferredHeight: 34
                        horizontalPadding: 3
                        text: qsTranslate("AdjustmentPanel", modelData)
                        checkable: true
                        checked: grading.zone === index
                        onClicked: grading.zone = index
                    }
                }
            }
            Repeater {
                model: panel.showingColor ? [QT_TR_NOOP("Hue"), QT_TR_NOOP("Saturation"), QT_TR_NOOP("Luminance")] : []
                delegate: AdjustmentSlider {
                    required property int index
                    required property string modelData
                    control: backend.firstGradingControl + grading.zone * 3 + index
                    // The hue's swatch shows the zone's tint.
                    swatch: index === 0 ? Qt.hsva(backend.values[control] / 360, 1, 1, 1) : theme.surface.clear
                    label: qsTranslate("AdjustmentPanel", modelData)
                    // The full name from the table, such as "Shadows hue".
                    accessibleName: qsTranslate("Adjustments", backend.controlLabels[control])
                }
            }
            Repeater {
                // Blending, then Balance, after the three zones' controls.
                model: panel.showingColor ? 2 : 0
                delegate: AdjustmentSlider {
                    required property int index
                    control: backend.firstGradingControl + 9 + index
                    label: qsTranslate("Adjustments", backend.controlLabels[control])
                }
            }
            // Auto tone, and white balance from a point that should be neutral (issue #13), on the
            // Develop tab.
            RowLayout {
                visible: effectTabs.currentIndex === 0
                Layout.fillWidth: true
                spacing: 4
                ActionButton {
                    objectName: "autoTone"
                    Layout.fillWidth: true
                    // Equal halves, whatever the labels' lengths.
                    Layout.preferredWidth: 1
                    Layout.preferredHeight: 38
                    horizontalPadding: 3
                    text: qsTr("Auto tone")
                    enabled: panel.canEdit && !panel.cropping
                    Accessible.description: qsTr("Sets exposure, highlights, shadows, whites, and blacks for a balanced range.")
                    onClicked: {
                        panel.adjusting()
                        backend.autoTone()
                    }
                }
                ActionButton {
                    objectName: "pickNeutral"
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    Layout.preferredHeight: 38
                    horizontalPadding: 3
                    text: qsTr("Pick neutral")
                    checkable: true
                    checked: panel.pickingNeutral
                    enabled: panel.canEdit && !panel.cropping
                    Accessible.description: neutralHint.text
                    onClicked: panel.togglePickNeutral()
                }
            }
            Label {
                id: neutralHint
                objectName: "neutralHint"
                visible: effectTabs.currentIndex === 0 && (panel.pickingNeutral || panel.neutralTooDark)
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: theme.text.secondary
                text: panel.neutralTooDark
                    ? qsTr("That point is too dark to set the white balance. Pick a lighter neutral area.")
                    : qsTr("Click a point in the photo that should be neutral gray or white.")
            }
            CurveEditor {
                id: curveEditor
                objectName: "curveEditor"
                visible: effectTabs.currentIndex === 0
                Layout.fillWidth: true
                Layout.topMargin: 6
                canEdit: panel.canEdit && !panel.cropping
                onAdjusting: panel.adjusting()
            }
            // Calibration (issue #237), last on the Develop tab, below the curve, as in Lightroom: Shadows
            // tint and each primary's hue and saturation, on top of the camera profile and look.
            Label {
                objectName: "calibrationHeading"
                Layout.topMargin: panel.compact ? 4 : 8
                visible: panel.showingDevelop
                text: qsTr("Calibration")
                color: theme.text.secondary
                Accessible.role: Accessible.Heading
            }
            Repeater {
                model: panel.showingDevelop ? backend.controlLabels.slice(backend.firstCalibrationControl) : []
                delegate: AdjustmentSlider {
                    required property int index
                    required property string modelData
                    control: backend.firstCalibrationControl + index
                    label: qsTranslate("Adjustments", modelData)
                }
            }
            GridLayout {
                visible: panel.showingAdjustments
                columns: 2
                rowSpacing: 2
                Layout.fillWidth: true
                ActionButton {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 38
                    horizontalPadding: 3
                    text: qsTr("Crop")
                    enabled: panel.canEdit && !backend.busy && !panel.cropping
                    onClicked: panel.startCrop()
                }
                ActionButton {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 38
                    horizontalPadding: 3
                    text: qsTr("Reset")
                    enabled: panel.canEdit && !panel.cropping
                    onClicked: backend.reset()
                }
                ActionButton {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 38
                    horizontalPadding: 3
                    text: qsTr("Rotate left")
                    enabled: panel.canEdit && !panel.cropping
                    onClicked: panel.rotate(false)
                }
                ActionButton {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 38
                    horizontalPadding: 3
                    text: qsTr("Rotate right")
                    enabled: panel.canEdit && !panel.cropping
                    onClicked: panel.rotate(true)
                }
                ActionButton {
                    objectName: "copySettings"
                    Layout.fillWidth: true
                    Layout.preferredHeight: 38
                    horizontalPadding: 3
                    text: qsTr("Copy settings")
                    enabled: panel.canEdit && !panel.cropping
                    onClicked: panel.copySettings()
                }
                ActionButton {
                    objectName: "pasteSettings"
                    Layout.fillWidth: true
                    Layout.preferredHeight: 38
                    horizontalPadding: 3
                    text: qsTr("Paste settings…")
                    enabled: panel.canEdit && !panel.cropping && backend.hasCopiedSettings
                    onClicked: panel.pasteSettings()
                }
                ActionButton {
                    objectName: "showEditPresets"
                    Layout.fillWidth: true
                    Layout.columnSpan: 2
                    Layout.preferredHeight: 38
                    horizontalPadding: 3
                    text: qsTr("Presets…")
                    enabled: panel.canEdit && !panel.cropping
                    onClicked: panel.showPresets()
                }
            }
        }
    }

    // Asks before taking a camera profile or look out of its store (issue #144, slice 5c).
    AppDialog {
        id: removeFromStore
        objectName: "removeFromStoreDialog"
        // "profile" or "look", and the entry the dialog names.
        property string kind: ""
        property string storeId: ""
        property string name: ""
        function ask(kind, storeId, name) {
            removeFromStore.kind = kind
            removeFromStore.storeId = storeId
            removeFromStore.name = name
            open()
        }
        title: kind === "profile" ? qsTr("Remove camera profile") : qsTr("Remove look")
        standardButtons: Dialog.Cancel
        ColumnLayout {
            width: parent.width
            Label {
                Layout.fillWidth: true
                Layout.maximumWidth: 420
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
                text: removeFromStore.kind === "profile"
                    ? qsTr("Remove the camera profile “%1” from Photo Lab? Photos that use it develop in the built-in camera color, and show it as missing, until you add the same file again. The file you added it from isn't changed.").arg(removeFromStore.name)
                    : qsTr("Remove the look “%1” from Photo Lab? Photos that use it develop without it, and show it as missing, until you add the same file again. The file you added it from isn't changed.").arg(removeFromStore.name)
            }
            ActionButton {
                objectName: "confirmRemoveFromStore"
                Layout.alignment: Qt.AlignRight
                text: qsTr("Remove")
                highlighted: true
                onClicked: {
                    removeFromStore.close()
                    const profile = removeFromStore.kind === "profile"
                    const removed = profile ? backend.removeCameraProfile(removeFromStore.storeId)
                                            : backend.removeLook(removeFromStore.storeId)
                    const message = removed ? qsTr("Removed “%1”.").arg(removeFromStore.name)
                                            : qsTr("“%1” couldn't be removed right now.").arg(removeFromStore.name)
                    if (profile)
                        profileStatus.text = message
                    else
                        lookStatus.text = message
                }
            }
        }
    }
}
