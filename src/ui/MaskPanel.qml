import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The Masks tab (issue #22): the open photo's masks, Add linear, Add radial, and Add brush, and the
// chosen mask's name, Invert, feather, and local adjustments, with its handles on the photo
// (MaskOverlay) and its overlay (O). A brush mask (slice 2) has the brush's settings instead of a
// feather: Paint or Erase, Size, Feather, and Flow, for the next strokes painted on the photo. Range
// masks (slice 3): a luminance mask's Low, High, and each end's smoothness; a color mask's samples,
// picked by clicking the photo (MaskOverlay), and Amount. Combining (slice 4): Add, Subtract, and
// Intersect each put a part of any kind on the chosen mask; its parts list then shows each part's
// mode, an Invert for it, and Remove, and the chosen part's handles, brush, or settings show.
// Select subject (issue #23) runs the model the user chose on this computer, in the background with
// Cancel, and adds what it found as a mask, or as a part from the combine menus; without a model
// the tab offers to choose its file. Select object (slice 4) first shows a box on the photo
// (ObjectBoxOverlay), drawn and moved there; Select runs the model on it, Cancel or Escape leaves.
ColumnLayout {
    id: maskPanel
    property bool canEdit: false
    property bool compact: false
    property bool showOverlay: false
    // The chosen mask, or -1; its handles show on the photo.
    property int chosen: -1
    readonly property var masks: backend.masks
    readonly property var current: chosen >= 0 && chosen < masks.length ? masks[chosen] : null
    // The chosen mask's chosen part (slice 4): its kind's settings show, and go to it.
    property int chosenPart: 0
    readonly property var part: current !== null ? current.parts[Math.min(chosenPart, current.parts.length - 1)] : null
    readonly property var kindLabels: [QT_TR_NOOP("Linear"), QT_TR_NOOP("Radial"), QT_TR_NOOP("Brush"),
                                       QT_TR_NOOP("Luminance range"), QT_TR_NOOP("Color range"),
                                       QT_TR_NOOP("Subject"), QT_TR_NOOP("Sky"), QT_TR_NOOP("People")]
    readonly property var kindKeys: ["linear", "radial", "brush", "luminance", "color", "subject", "sky", "people"]
    readonly property int subjectKind: 5
    readonly property int skyKind: 6
    readonly property int peopleKind: 7
    // Only in the combine menu: the subject, inverted; and the object in a box.
    readonly property int backgroundKind: 8
    readonly property int objectKind: 9
    readonly property var combineLabels: kindLabels.concat([QT_TR_NOOP("Background"), QT_TR_NOOP("Object")])
    // A selection can start: none running, and room for it; and its model.
    readonly property bool canStartSelection: canEdit && !backend.masksUnknown && !backend.autoMaskRunning && !backend.depthRunning
                                              && !backend.autoModelChecking && autoMaskCount < backend.maxAutoMasks
    readonly property bool canSelectSubject: canStartSelection && backend.subjectModelReady
    readonly property bool canSelectSky: canStartSelection && backend.skyModelReady
    readonly property bool canSelectPeople: canStartSelection && backend.peopleModelReady
    readonly property bool canSelectObject: canStartSelection && backend.objectModelReady
    function canSelect(select) {
        return select === "sky" ? canSelectSky : select === "people" ? canSelectPeople
             : select === "object" ? canSelectObject : canSelectSubject
    }
    // While the tab shows, the photo without masks, which a color sample, a range mask's overlay, and a
    // selection read, is developed on a worker after each render (issue #273), so a click finds it
    // ready rather than developing it on the GUI thread. A mask's own edits don't change it.
    readonly property bool preparesMaskBase: visible && canEdit
    onPreparesMaskBaseChanged: if (preparesMaskBase) backend.prepareMaskBase()
    Connections {
        target: backend
        enabled: maskPanel.preparesMaskBase
        function onPreviewChanged() { backend.prepareMaskBase() }
    }
    // What a selection kind (subjectKind and up) runs: the background is the subject, inverted.
    function kindSelect(kind) {
        return kind === backgroundKind ? "subject" : kind === objectKind ? "object" : kindKeys[kind]
    }

    // Select object's box tool: shown on the photo while drawingBox, for a new mask (boxMask -1) or
    // a part of boxMask combined as boxMode. The box is left, top, right, bottom as fractions of the
    // photo as shown; it starts on the middle of the photo, so it can be moved by keyboard alone.
    property bool drawingBox: false
    // The mask's id, so the box stays with its mask as masks come and go (review of #226).
    property string boxMask: ""
    property int boxMode: 0
    property var objectBox: [0.25, 0.25, 0.75, 0.75]
    function startBox(mask, mode) {
        adjusting()
        boxMask = mask >= 0 && mask < masks.length ? masks[mask].id : ""
        boxMode = mode
        objectBox = [0.25, 0.25, 0.75, 0.75]
        drawingBox = true
    }
    function cancelBox() { drawingBox = false }
    function boxMaskIndex() { return boxMask === "" ? -1 : masks.findIndex(mask => mask.id === boxMask) }
    function confirmBox() {
        if (!drawingBox || !canSelectObject)
            return
        const index = boxMaskIndex()
        if (boxMask !== "" && index < 0) {
            cancelBox()
            return
        }
        adjusting()
        if (backend.selectObject(objectBox[0], objectBox[1], objectBox[2], objectBox[3], index, boxMode))
            drawingBox = false
    }
    // Leaving the tab, another photo, or no longer editable: the box goes; and a part's box when
    // its mask does.
    onVisibleChanged: if (!visible) cancelBox()
    onCanEditChanged: if (!canEdit) cancelBox()
    // The keyboard focus, on a corner of the box, comes back to the Object button (review of #226).
    onDrawingBoxChanged: {
        const focused = Window.activeFocusItem
        if (!drawingBox && focused && String(focused.objectName).startsWith("objectBoxCorner"))
            selectButtons.itemAt(selectButtons.count - 1).forceActiveFocus()
    }
    // A model's license, and the terms of the data that trained it where they differ.
    function modelTerms(select, license) {
        const training = backend.autoModelTraining(select)
        return training ? qsTr("%1 license; %2").arg(license).arg(training) : qsTr("%1 license").arg(license)
    }
    function isAutoKind(kind) { return kind === "subject" || kind === "sky" || kind === "people" || kind === "object" }
    // The photo's automatic selections, at most backend.maxAutoMasks.
    readonly property int autoMaskCount: masks.reduce((count, mask) => count
                                             + mask.parts.filter(part => isAutoKind(part.kind)).length, 0)
    readonly property var modeLabels: ({add: QT_TR_NOOP("Add"), subtract: QT_TR_NOOP("Subtract"),
                                        intersect: QT_TR_NOOP("Intersect")})
    readonly property bool editingText: nameField.activeFocus
    // The local controls in Mask::Local order.
    readonly property var localLabels: [QT_TR_NOOP("Exposure"), QT_TR_NOOP("Contrast"), QT_TR_NOOP("Highlights"),
                                        QT_TR_NOOP("Shadows"), QT_TR_NOOP("Temperature"), QT_TR_NOOP("Tint"),
                                        QT_TR_NOOP("Saturation")]
    signal adjusting()
    signal toggleOverlay()

    // The brush, for strokes still to paint: Size 1 to 100 is a radius of size / 400 half diagonals.
    readonly property bool brushChosen: part !== null && part.kind === "brush"
    readonly property bool luminanceChosen: part !== null && part.kind === "luminance"
    readonly property bool colorChosen: part !== null && part.kind === "color"
    readonly property bool autoChosen: part !== null && isAutoKind(part.kind)
    property int brushSize: 20
    property int brushFeather: 50
    property int brushFlow: 100
    property bool brushErase: false
    readonly property real brushRadius: brushSize / 400
    // [ and ] (WindowShortcuts, only while a brush mask is chosen): a quarter smaller or larger.
    function resizeBrush(larger) {
        brushSize = Math.max(1, Math.min(100, larger ? Math.max(brushSize + 1, Math.round(brushSize * 1.25))
                                                    : Math.min(brushSize - 1, Math.round(brushSize / 1.25))))
    }

    spacing: compact ? 2 : 4
    // Another photo starts on its first mask; a deleted mask moves the choice to the one before.
    readonly property int photo: backend.selected
    onPhotoChanged: {
        cancelBox()
        chosen = backend.masks.length > 0 ? 0 : -1
        chosenPart = 0
        rememberPart()
    }
    onMasksChanged: {
        if (drawingBox && boxMask !== "" && boxMaskIndex() < 0)
            cancelBox()
        if (chosen >= masks.length)
            chosen = masks.length - 1
        else if (chosen < 0 && masks.length > 0)
            chosen = 0
        followParts()
    }
    // The chosen part stays on the same part as parts come and go (review of #215): when the chosen
    // mask's count of parts changes (a part added or removed, by the panel, undo, or redo), the part
    // whose settings match the chosen one's, if just one does, becomes the chosen part; otherwise it
    // is kept within the parts. Settings changing with the count the same keep the choice.
    property string partsMask: ""
    property int partsCount: 0
    property string chosenKey: ""
    function partKey(part) {
        // Not its mode: removing the first part makes the next one's add.
        return JSON.stringify([part.kind, part.invert, part.feather, part.strokes, part.low, part.high,
                               part.lowSmoothness, part.highSmoothness, part.amount,
                               part.samples.map(sample => [sample.l, sample.a, sample.b])])
    }
    function rememberPart() {
        // The masks as they are now: current may not have followed them yet.
        const mask = chosen >= 0 && chosen < masks.length ? masks[chosen] : null
        partsMask = mask ? mask.id : ""
        partsCount = mask ? mask.parts.length : 0
        chosenKey = mask && chosenPart < mask.parts.length ? partKey(mask.parts[chosenPart]) : ""
    }
    function followParts() {
        const mask = chosen >= 0 && chosen < masks.length ? masks[chosen] : null
        if (!mask) {
            rememberPart()
            return
        }
        let next = chosenPart
        if (mask.id === partsMask && mask.parts.length !== partsCount && chosenKey !== "") {
            const matches = []
            for (let p = 0; p < mask.parts.length; ++p)
                if (partKey(mask.parts[p]) === chosenKey)
                    matches.push(p)
            if (matches.length === 1)
                next = matches[0]
        }
        next = Math.max(0, Math.min(next, mask.parts.length - 1))
        if (next !== chosenPart)
            chosenPart = next
        rememberPart()
    }
    onChosenPartChanged: rememberPart()
    // Removes a part from the panel: a part before the chosen one moves the choice with it; the
    // chosen part itself moves it to the part before, as a deleted mask does.
    function removePart(index) {
        adjusting()
        const target = index < chosenPart || (index === chosenPart && index > 0) ? chosenPart - 1 : chosenPart
        if (backend.removeMaskPart(chosen, index))
            chosenPart = Math.max(0, target)
    }
    // The field follows the chosen mask, and its name as undo and redo change it, except while typed in.
    function nameOf(index) { return index >= 0 && index < masks.length ? masks[index].name : "" }
    onChosenChanged: {
        // A part's box belongs to the mask it was started on.
        if (boxMask !== "")
            cancelBox()
        nameField.text = nameOf(chosen)
        chosenPart = 0
        rememberPart()
    }
    onCurrentChanged: if (!nameField.activeFocus) nameField.text = nameOf(chosen)

    function add(kind) {
        // Another kind of mask closes the box (review of #226).
        cancelBox()
        adjusting()
        const index = backend.addMask(kind)
        if (index >= 0)
            chosen = index
    }
    // A part of kind (0 linear to 4 color) on the chosen mask, added (0), subtracted (1), or
    // intersected (2); it becomes the chosen part.
    function addPart(kind, mode) {
        adjusting()
        if (kind === objectKind) {
            startBox(chosen, mode)
            return
        }
        cancelBox()
        if (kind >= subjectKind) {
            backend.selectAuto(kindSelect(kind), chosen, mode, kind === backgroundKind)
            return
        }
        const index = backend.addMaskPart(chosen, kind, mode)
        if (index >= 0)
            chosenPart = index
    }
    // A selection that finished: its mask, and a part it added, become the chosen ones.
    Connections {
        target: backend
        function onAutoMaskSelected(mask, message) {
            if (mask < 0)
                return
            maskPanel.chosen = mask
            maskPanel.chosenPart = maskPanel.masks[mask].parts.length - 1
            maskPanel.rememberPart()
        }
    }
    function partName(part) {
        // An object (issue #23 slice 4) is selected with a box on the photo, not from the menus.
        if (part.kind === "object")
            return qsTr("Object")
        return qsTranslate("MaskPanel", kindLabels[Math.max(0, kindKeys.indexOf(part.kind))])
    }

    Label {
        objectName: "masksUnknown"
        visible: backend.masksUnknown
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        color: theme.text.secondary
        text: qsTr("This photo has masks from a newer Photo Lab. This version can't show or change them, and keeps them as they are.")
    }
    RowLayout {
        Layout.fillWidth: true
        spacing: 4
        ActionButton {
            objectName: "addLinearMask"
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            horizontalPadding: 3
            text: qsTr("Add linear")
            enabled: maskPanel.canEdit && !backend.masksUnknown && maskPanel.masks.length < backend.maxMasks
            onClicked: maskPanel.add(0)
        }
        ActionButton {
            objectName: "addRadialMask"
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            horizontalPadding: 3
            text: qsTr("Add radial")
            enabled: maskPanel.canEdit && !backend.masksUnknown && maskPanel.masks.length < backend.maxMasks
            onClicked: maskPanel.add(1)
        }
    }
    ActionButton {
        objectName: "addBrushMask"
        Layout.fillWidth: true
        horizontalPadding: 3
        text: qsTr("Add brush")
        enabled: maskPanel.canEdit && !backend.masksUnknown && maskPanel.masks.length < backend.maxMasks
        onClicked: maskPanel.add(2)
    }
    RowLayout {
        Layout.fillWidth: true
        spacing: 4
        ActionButton {
            objectName: "addLuminanceMask"
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            horizontalPadding: 3
            text: qsTr("Add luminance")
            Accessible.name: qsTr("Add luminance range")
            enabled: maskPanel.canEdit && !backend.masksUnknown && maskPanel.masks.length < backend.maxMasks
            onClicked: maskPanel.add(3)
        }
        ActionButton {
            objectName: "addColorMask"
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            horizontalPadding: 3
            text: qsTr("Add color")
            Accessible.name: qsTr("Add color range")
            enabled: maskPanel.canEdit && !backend.masksUnknown && maskPanel.masks.length < backend.maxMasks
            onClicked: maskPanel.add(4)
        }
    }
    // Automatic selections (issue #23).
    Label {
        Layout.fillWidth: true
        Layout.topMargin: 4
        color: theme.text.secondary
        text: qsTr("Select automatically")
    }
    GridLayout {
        Layout.fillWidth: true
        columns: 2
        columnSpacing: 4
        rowSpacing: 4
        Repeater {
            id: selectButtons
            // What each button selects: the subject, the sky, the subject inverted, people, or an object.
            model: [{name: "addSubjectMask", text: QT_TR_NOOP("Subject"), accessible: QT_TR_NOOP("Select subject"),
                     select: "subject", invert: false},
                    {name: "addSkyMask", text: QT_TR_NOOP("Sky"), accessible: QT_TR_NOOP("Select sky"),
                     select: "sky", invert: false},
                    {name: "addBackgroundMask", text: QT_TR_NOOP("Background"),
                     accessible: QT_TR_NOOP("Select background"), select: "subject", invert: true},
                    {name: "addPeopleMask", text: QT_TR_NOOP("People"), accessible: QT_TR_NOOP("Select people"),
                     select: "people", invert: false},
                    {name: "addObjectMask", text: QT_TR_NOOP("Object"), accessible: QT_TR_NOOP("Select object"),
                     select: "object", invert: false}]
            delegate: ActionButton {
                required property var modelData
                objectName: modelData.name
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                horizontalPadding: 3
                text: qsTranslate("MaskPanel", modelData.text)
                Accessible.name: qsTranslate("MaskPanel", modelData.accessible)
                enabled: maskPanel.canSelect(modelData.select) && maskPanel.masks.length < backend.maxMasks
                         && !maskPanel.drawingBox
                onClicked: {
                    if (modelData.select === "object") {
                        maskPanel.startBox(-1, 0)
                        return
                    }
                    maskPanel.adjusting()
                    backend.selectAuto(modelData.select, -1, 0, modelData.invert)
                }
            }
        }
    }
    // The box tool: what to do, Select, and Cancel.
    ColumnLayout {
        objectName: "objectBoxTool"
        visible: maskPanel.drawingBox
        Layout.fillWidth: true
        spacing: 4
        Label {
            objectName: "objectBoxHint"
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: qsTr("Drag a box around the object on the photo, or move its corners with Tab and the arrow keys. Then select it, or press Escape to cancel.")
        }
        RowLayout {
            Layout.fillWidth: true
            spacing: 4
            ActionButton {
                objectName: "selectObjectBox"
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                horizontalPadding: 3
                text: qsTr("Select")
                Accessible.name: qsTr("Select the object in the box")
                highlighted: true
                enabled: maskPanel.canSelectObject
                onClicked: maskPanel.confirmBox()
            }
            ActionButton {
                objectName: "cancelObjectBox"
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                horizontalPadding: 3
                text: qsTr("Cancel")
                Accessible.name: qsTr("Cancel the box")
                onClicked: maskPanel.cancelBox()
            }
        }
    }
    RowLayout {
        visible: backend.autoMaskRunning
        Layout.fillWidth: true
        spacing: 6
        BusyIndicator {
            running: backend.autoMaskRunning
            Layout.preferredWidth: 24
            Layout.preferredHeight: 24
        }
        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: backend.autoMaskMessage
        }
        ActionButton {
            objectName: "cancelAutoMask"
            text: qsTr("Cancel")
            Accessible.name: qsTr("Cancel the selection")
            onClicked: backend.cancelAutoMask()
        }
    }
    Label {
        objectName: "autoMaskMessage"
        visible: !backend.autoMaskRunning && text !== ""
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        color: theme.text.secondary
        text: backend.autoMaskMessage
    }
    ColumnLayout {
        visible: !backend.subjectModelReady || !backend.skyModelReady || !backend.peopleModelReady
                 || !backend.objectModelReady
        Layout.fillWidth: true
        spacing: 4
        Label {
            objectName: "subjectModelNeeded"
            visible: !backend.subjectModelReady
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: theme.text.secondary
            text: qsTr("Select subject and Select background need the %1 model file (%2).")
                  .arg(backend.subjectModelName).arg(maskPanel.modelTerms("subject", backend.subjectModelLicense))
        }
        Label {
            objectName: "skyModelNeeded"
            visible: !backend.skyModelReady
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: theme.text.secondary
            text: qsTr("Select sky needs the %1 model file (%2).")
                  .arg(backend.skyModelName).arg(maskPanel.modelTerms("sky", backend.skyModelLicense))
        }
        Label {
            objectName: "peopleModelNeeded"
            visible: !backend.peopleModelReady
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: theme.text.secondary
            text: qsTr("Select people needs the %1 model file (%2).")
                  .arg(backend.peopleModelName).arg(maskPanel.modelTerms("people", backend.peopleModelLicense))
        }
        Label {
            // Two files, chosen one at a time: what is still missing.
            objectName: "objectModelNeeded"
            visible: !backend.objectModelReady
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: theme.text.secondary
            text: (backend.objectEncoderReady
                   ? qsTr("Select object also needs the %1 file (%2).").arg(backend.objectDecoderName)
                   : backend.objectDecoderReady
                   ? qsTr("Select object also needs the %1 file (%2).").arg(backend.objectEncoderName)
                   : qsTr("Select object needs two files, the %1 and the %2 (%3).")
                         .arg(backend.objectEncoderName).arg(backend.objectDecoderName))
                  .arg(maskPanel.modelTerms("object", backend.objectModelLicense))
        }
        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: theme.text.secondary
            text: qsTr("Photo Lab doesn't include or download models. They run on this computer only. Check the training data's terms before commercial use.")
        }
        ActionButton {
            objectName: "chooseAutoModel"
            Layout.fillWidth: true
            horizontalPadding: 3
            text: qsTr("Choose model file…")
            enabled: !backend.autoModelChecking && !backend.autoMaskRunning && !backend.depthRunning
            onClicked: backend.chooseAutoModel()
        }
    }
    Label {
        visible: maskPanel.masks.length === 0 && !backend.masksUnknown
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        color: theme.text.secondary
        text: qsTr("A mask adjusts part of the photo: a linear one fades across it, a radial one inside or outside an ellipse, a brush where you paint, a luminance or color range where the photo has those tones or colors, and a subject, the sky, the background, people, or an object you draw a box around where a model finds them.")
    }
    Repeater {
        model: maskPanel.masks
        delegate: ActionButton {
            required property int index
            required property var modelData
            objectName: "mask" + index
            Layout.fillWidth: true
            Layout.preferredHeight: 34
            horizontalPadding: 6
            checkable: true
            checked: maskPanel.chosen === index
            highlighted: checked
            text: modelData.invert ? qsTr("%1 (inverted)").arg(modelData.name) : modelData.name
            Accessible.name: text
            onClicked: maskPanel.chosen = index
        }
    }
    ColumnLayout {
        visible: maskPanel.current !== null
        Layout.fillWidth: true
        Layout.topMargin: 6
        spacing: maskPanel.compact ? 2 : 4
        Label {
            objectName: "maskHint"
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: theme.text.secondary
            text: maskPanel.brushChosen ? qsTr("Paint on the photo to add to the mask, or erase to take it away. [ and ] change the size.")
                : maskPanel.luminanceChosen ? qsTr("The mask covers the photo's tones from Low to High, fading out over each end's smoothness.")
                : maskPanel.colorChosen ? qsTr("Click the photo to pick the color to adjust; Shift-click to add another, up to 5. Amount widens the range around them.")
                : maskPanel.autoChosen && maskPanel.part.invert
                  ? (maskPanel.part.kind === "sky"
                     ? qsTr("The model found the sky, and this part is inverted, so it covers everything else. To correct it, add or subtract a brush with the menus below.")
                     : maskPanel.part.kind === "people"
                     ? qsTr("The model found the people, and this part is inverted, so it covers everything else. To correct it, add or subtract a brush with the menus below.")
                     : maskPanel.part.kind === "object"
                     ? qsTr("The model found the object in your box, and this part is inverted, so it covers everything else. To correct it, add or subtract a brush with the menus below.")
                     : qsTr("The model found the subject, and this part is inverted, so it covers everything else. To correct it, add or subtract a brush with the menus below."))
                // A Background mask: the subject as its first part, the whole mask inverted.
                : maskPanel.part !== null && maskPanel.part.kind === "subject" && maskPanel.current.invert
                  && Math.min(maskPanel.chosenPart, maskPanel.current.parts.length - 1) === 0
                  ? qsTr("The model found the subject, and this mask covers everything else. A brush added below adds to the subject, so it takes away from the background; subtract one to add to the background.")
                : maskPanel.autoChosen && maskPanel.part !== null ? (maskPanel.part.kind === "sky"
                                          ? qsTr("The model found this sky. To correct it, add or subtract a brush with the menus below.")
                                          : maskPanel.part.kind === "people"
                                          ? qsTr("The model found the people in this photo. To correct it, add or subtract a brush with the menus below.")
                                          : maskPanel.part.kind === "object"
                                          ? qsTr("The model found the object in your box. To correct it, add or subtract a brush with the menus below.")
                                          : qsTr("The model found this subject. To correct it, add or subtract a brush with the menus below."))
                : qsTr("Drag the handles on the photo to place the mask.")
        }
        AppTextField {
            id: nameField
            objectName: "maskName"
            Layout.fillWidth: true
            Layout.topMargin: 8
            enabled: maskPanel.canEdit
            maximumLength: 64
            placeholderText: qsTr("Mask name")
            Accessible.name: qsTr("Mask name")
            onEditingFinished: {
                if (maskPanel.current && text.trim() !== maskPanel.current.name
                        && !backend.renameMask(maskPanel.chosen, text))
                    text = maskPanel.current.name
                else if (maskPanel.current)
                    text = maskPanel.current.name
            }
            Keys.onEscapePressed: {
                text = maskPanel.current ? maskPanel.current.name : ""
                focus = false
            }
        }
        RowLayout {
            Layout.fillWidth: true
            AppCheckBox {
                id: invertBox
                objectName: "maskInvert"
                text: qsTr("Invert")
                enabled: maskPanel.canEdit
                onToggled: backend.setMaskInvert(maskPanel.chosen, checked)
                Binding on checked { value: maskPanel.current ? maskPanel.current.invert : false }
            }
            AppCheckBox {
                objectName: "maskOverlay"
                Layout.fillWidth: true
                text: qsTr("Overlay")
                checked: maskPanel.showOverlay
                onClicked: maskPanel.toggleOverlay()
            }
        }
        // Combining (slice 4): a part of any kind, added to the mask, taken from it, or keeping only
        // where both are. Wrapping where a wide font leaves three buttons no room in a row.
        Flow {
            Layout.fillWidth: true
            spacing: 4
            Repeater {
                model: [{name: "combineAdd", label: QT_TR_NOOP("Add"), help: QT_TR_NOOP("Add to the mask")},
                        {name: "combineSubtract", label: QT_TR_NOOP("Subtract"), help: QT_TR_NOOP("Subtract from the mask")},
                        {name: "combineIntersect", label: QT_TR_NOOP("Intersect"), help: QT_TR_NOOP("Intersect with the mask")}]
                delegate: ActionButton {
                    id: combine
                    required property int index
                    required property var modelData
                    objectName: modelData.name
                    width: Math.min(implicitWidth, parent.width)
                    horizontalPadding: 6
                    iconName: "chevron-down"
                    text: qsTranslate("MaskPanel", modelData.label)
                    Accessible.name: qsTranslate("MaskPanel", modelData.help)
                    Accessible.role: Accessible.ButtonMenu
                    enabled: maskPanel.canEdit && maskPanel.current !== null
                             && maskPanel.current.parts.length < backend.maxMaskParts
                    onClicked: {
                        kindMenu.mode = index
                        kindMenu.popup(combine, 0, combine.height)
                    }
                }
            }
        }
        AppMenu {
            id: kindMenu
            objectName: "combineKinds"
            property int mode: 0
            Repeater {
                model: maskPanel.combineLabels
                delegate: AppMenuItem {
                    required property int index
                    required property string modelData
                    objectName: "combineKind" + index
                    text: qsTranslate("MaskPanel", modelData)
                    enabled: index < maskPanel.subjectKind || maskPanel.canSelect(maskPanel.kindSelect(index))
                    onTriggered: maskPanel.addPart(index, kindMenu.mode)
                }
            }
        }
        // The parts, in the order they combine: each one's mode and kind, chosen to edit, its own
        // Invert, and Remove (not the last: delete the mask instead).
        ColumnLayout {
            visible: maskPanel.current !== null && maskPanel.current.parts.length > 1
            Layout.fillWidth: true
            spacing: 2
            Label { Layout.fillWidth: true; color: theme.text.secondary; text: qsTr("Parts") }
            Repeater {
                model: maskPanel.current !== null && maskPanel.current.parts.length > 1 ? maskPanel.current.parts : []
                // The part's button on its own line, Invert and Remove below it: on one line, with
                // wide fonts (DejaVu), they took the panel's width and left the button none.
                delegate: ColumnLayout {
                    id: partRow
                    required property int index
                    required property var modelData
                    readonly property string label: qsTr("%1 %2").arg(qsTranslate("MaskPanel", maskPanel.modeLabels[modelData.mode]))
                                                                 .arg(maskPanel.partName(modelData))
                    Layout.fillWidth: true
                    spacing: 0
                    ActionButton {
                        objectName: "maskPart" + partRow.index
                        Layout.fillWidth: true
                        horizontalPadding: 8
                        wrapMode: Text.Wrap
                        checkable: true
                        checked: maskPanel.chosenPart === partRow.index
                        highlighted: checked
                        text: partRow.label
                        Accessible.name: qsTr("Part %1: %2").arg(partRow.index + 1).arg(partRow.label)
                        onClicked: maskPanel.chosenPart = partRow.index
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 4
                        AppCheckBox {
                            objectName: "partInvert" + partRow.index
                            text: qsTr("Invert")
                            Accessible.name: qsTr("Invert part %1").arg(partRow.index + 1)
                            enabled: maskPanel.canEdit
                            // Kept to the part's invert as undo and redo change it, after a click too.
                            Binding on checked { value: partRow.modelData.invert }
                            onToggled: {
                                maskPanel.adjusting()
                                backend.setMaskPartInvert(maskPanel.chosen, partRow.index, checked)
                            }
                        }
                        Item { Layout.fillWidth: true }
                        ActionButton {
                            objectName: "removePart" + partRow.index
                            horizontalPadding: 8
                            text: qsTr("Remove")
                            Accessible.name: qsTr("Remove part %1").arg(partRow.index + 1)
                            enabled: maskPanel.canEdit
                            onClicked: maskPanel.removePart(partRow.index)
                        }
                    }
                }
            }
        }
        // The brush's settings, for the strokes still to paint.
        ColumnLayout {
            visible: maskPanel.brushChosen
            Layout.fillWidth: true
            spacing: 0
            RowLayout {
                Layout.fillWidth: true
                spacing: 4
                ActionButton {
                    objectName: "brushPaint"
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    horizontalPadding: 3
                    text: qsTr("Paint")
                    highlighted: !maskPanel.brushErase
                    Accessible.checked: !maskPanel.brushErase
                    onClicked: maskPanel.brushErase = false
                }
                ActionButton {
                    objectName: "brushErase"
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    horizontalPadding: 3
                    text: qsTr("Erase")
                    highlighted: maskPanel.brushErase
                    Accessible.checked: maskPanel.brushErase
                    onClicked: maskPanel.brushErase = true
                }
            }
            Repeater {
                model: [{key: "brushSize", label: QT_TR_NOOP("Size"), from: 1},
                        {key: "brushFeather", label: QT_TR_NOOP("Feather"), from: 0},
                        {key: "brushFlow", label: QT_TR_NOOP("Flow"), from: 1}]
                delegate: ColumnLayout {
                    id: setting
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: 0
                    RowLayout {
                        Layout.fillWidth: true
                        Label { Layout.fillWidth: true; text: qsTranslate("MaskPanel", setting.modelData.label) }
                        Label {
                            objectName: setting.modelData.key + "Value"
                            color: theme.text.secondary
                            text: maskPanel[setting.modelData.key]
                        }
                    }
                    AppSlider {
                        objectName: setting.modelData.key
                        Layout.fillWidth: true
                        Layout.preferredHeight: maskPanel.compact ? 18 : 26
                        from: setting.modelData.from
                        to: 100
                        stepSize: 1
                        value: maskPanel[setting.modelData.key]
                        Accessible.name: qsTr("Brush %1").arg(qsTranslate("MaskPanel", setting.modelData.label))
                        onMoved: maskPanel[setting.modelData.key] = value
                    }
                }
            }
        }
        // A luminance range: L* from Low to High, each end fading over its smoothness.
        Repeater {
            model: maskPanel.luminanceChosen
                ? [{key: "low", label: QT_TR_NOOP("Low"), name: "maskLow"},
                   {key: "high", label: QT_TR_NOOP("High"), name: "maskHigh"},
                   {key: "lowSmoothness", label: QT_TR_NOOP("Low smoothness"), name: "maskLowSmoothness"},
                   {key: "highSmoothness", label: QT_TR_NOOP("High smoothness"), name: "maskHighSmoothness"}]
                : []
            delegate: ColumnLayout {
                id: range
                required property int index
                required property var modelData
                readonly property int amount: maskPanel.part ? maskPanel.part[modelData.key] : 0
                Layout.fillWidth: true
                spacing: 0
                RowLayout {
                    Layout.fillWidth: true
                    Label { Layout.fillWidth: true; text: qsTranslate("MaskPanel", range.modelData.label) }
                    Label { objectName: range.modelData.name + "Value"; color: theme.text.secondary; text: range.amount }
                }
                AppSlider {
                    objectName: range.modelData.name
                    Layout.fillWidth: true
                    Layout.preferredHeight: maskPanel.compact ? 18 : 26
                    // Low can't pass High, nor High Low.
                    from: range.index === 1 && maskPanel.part ? maskPanel.part.low : 0
                    to: range.index === 0 && maskPanel.part ? maskPanel.part.high : 100
                    stepSize: 1
                    value: range.amount
                    enabled: maskPanel.canEdit
                    Accessible.name: qsTr("Luminance %1").arg(qsTranslate("MaskPanel", range.modelData.label))
                    onMoved: {
                        maskPanel.adjusting()
                        backend.setMaskRange(maskPanel.chosen, range.index, value, maskPanel.chosenPart)
                        if (!pressed)
                            backend.finishAdjustment()
                    }
                    onPressedChanged: if (!pressed) backend.finishAdjustment()
                }
            }
        }
        // A color range: its samples, each removable, and how far around them it reaches.
        ColumnLayout {
            visible: maskPanel.colorChosen
            Layout.fillWidth: true
            spacing: 2
            Label {
                objectName: "maskSampleCount"
                Layout.fillWidth: true
                color: theme.text.secondary
                text: maskPanel.part && maskPanel.colorChosen
                    ? (maskPanel.part.samples.length === 0 ? qsTr("No color picked yet.")
                                                           : qsTr("%1 of 5 colors").arg(maskPanel.part.samples.length))
                    : ""
            }
            Repeater {
                model: maskPanel.colorChosen && maskPanel.part ? maskPanel.part.samples : []
                delegate: RowLayout {
                    id: sample
                    required property int index
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: 6
                    Rectangle {
                        objectName: "maskSample" + sample.index
                        width: 22
                        height: 22
                        radius: theme.radii.small
                        color: sample.modelData.color
                        border.color: theme.photo.swatchBorder
                        Accessible.role: Accessible.Graphic
                        Accessible.name: qsTr("Color %1").arg(sample.index + 1)
                    }
                    Label {
                        Layout.fillWidth: true
                        color: theme.text.secondary
                        elide: Text.ElideRight
                        text: qsTr("L %1  a %2  b %3").arg(Math.round(sample.modelData.l))
                                  .arg(Math.round(sample.modelData.a)).arg(Math.round(sample.modelData.b))
                    }
                    ActionButton {
                        objectName: "removeSample" + sample.index
                        horizontalPadding: 6
                        text: qsTr("Remove")
                        Accessible.name: qsTr("Remove color %1").arg(sample.index + 1)
                        enabled: maskPanel.canEdit
                        onClicked: {
                            maskPanel.adjusting()
                            backend.removeMaskSample(maskPanel.chosen, sample.index, maskPanel.chosenPart)
                        }
                    }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                Label { Layout.fillWidth: true; text: qsTr("Amount") }
                Label {
                    objectName: "maskAmountValue"
                    color: theme.text.secondary
                    text: maskPanel.part ? maskPanel.part.amount : 0
                }
            }
            AppSlider {
                objectName: "maskAmount"
                Layout.fillWidth: true
                Layout.preferredHeight: maskPanel.compact ? 18 : 26
                from: 0
                to: 100
                stepSize: 1
                value: maskPanel.part ? maskPanel.part.amount : 0
                enabled: maskPanel.canEdit
                Accessible.name: qsTr("Color range amount")
                onMoved: {
                    maskPanel.adjusting()
                    backend.setMaskAmount(maskPanel.chosen, value, maskPanel.chosenPart)
                    if (!pressed)
                        backend.finishAdjustment()
                }
                onPressedChanged: if (!pressed) backend.finishAdjustment()
            }
        }
        ColumnLayout {
            visible: maskPanel.part !== null && maskPanel.part.kind === "radial"
            Layout.fillWidth: true
            spacing: 0
            RowLayout {
                Layout.fillWidth: true
                Label { Layout.fillWidth: true; text: qsTr("Feather") }
                Label { color: theme.text.secondary; text: maskPanel.part ? maskPanel.part.feather : 0 }
            }
            AppSlider {
                objectName: "maskFeather"
                Layout.fillWidth: true
                Layout.preferredHeight: maskPanel.compact ? 18 : 26
                from: 0
                to: 100
                stepSize: 1
                value: maskPanel.part ? maskPanel.part.feather : 0
                enabled: maskPanel.canEdit
                Accessible.name: qsTr("Feather")
                onMoved: {
                    maskPanel.adjusting()
                    backend.setMaskFeather(maskPanel.chosen, value, maskPanel.chosenPart)
                    if (!pressed)
                        backend.finishAdjustment()
                }
                onPressedChanged: if (!pressed) backend.finishAdjustment()
            }
        }
        Repeater {
            model: maskPanel.localLabels
            delegate: ColumnLayout {
                id: local
                required property int index
                required property string modelData
                readonly property int amount: maskPanel.current ? maskPanel.current.local[index] : 0
                Layout.fillWidth: true
                spacing: 0
                RowLayout {
                    Layout.fillWidth: true
                    Label { Layout.fillWidth: true; text: qsTranslate("MaskPanel", local.modelData) }
                    Label {
                        objectName: "maskLocalValue" + local.index
                        color: theme.text.secondary
                        // A local Exposure of 100 adds 3 EV.
                        text: local.index === 0
                            ? qsTr("%1 EV").arg((local.amount * 3 / 100).toLocaleString(Qt.locale(), 'f', 2))
                            : local.amount.toLocaleString(Qt.locale(), 'f', 0)
                    }
                }
                AppSlider {
                    objectName: "maskLocal" + local.index
                    Layout.fillWidth: true
                    Layout.preferredHeight: maskPanel.compact ? 18 : 26
                    from: -100
                    to: 100
                    stepSize: 1
                    value: local.amount
                    enabled: maskPanel.canEdit
                    Accessible.name: qsTr("Mask %1").arg(qsTranslate("MaskPanel", local.modelData))
                    onMoved: {
                        maskPanel.adjusting()
                        backend.setMaskLocal(maskPanel.chosen, local.index, value)
                        if (!pressed)
                            backend.finishAdjustment()
                    }
                    onPressedChanged: if (!pressed) backend.finishAdjustment()
                }
            }
        }
        GridLayout {
            columns: 2
            Layout.fillWidth: true
            ActionButton {
                objectName: "resetMask"
                Layout.fillWidth: true
                horizontalPadding: 3
                text: qsTr("Reset mask")
                enabled: maskPanel.canEdit
                onClicked: backend.resetMask(maskPanel.chosen)
            }
            ActionButton {
                objectName: "deleteMask"
                Layout.fillWidth: true
                horizontalPadding: 3
                text: qsTr("Delete mask")
                enabled: maskPanel.canEdit
                onClicked: backend.removeMask(maskPanel.chosen)
            }
        }
    }
}
