pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The shown photo's keywords as chips, and a field that adds one or several, separated by commas,
// with completion from the keywords other photos carry. Tab reaches each chip, and Delete or
// Backspace removes it; its close button does the same with the mouse. Changes are saved at once and
// aren't part of the adjustment undo history.
ColumnLayout {
    id: keywordEditor
    // The key of the photo shown, which addKeyword and removeKeyword take.
    required property string photo
    required property var keywords
    required property bool canEdit
    property bool compact: false
    property string error: ""
    readonly property bool editingText: input.activeFocus
    // The keyword being typed: the text after the last comma.
    readonly property string typed: {
        const parts = input.text.split(/[,،]/)
        return parts[parts.length - 1].trim()
    }
    readonly property var suggestions: {
        const current = keywordEditor.keywords
        return typed !== "" && canEdit ? backend.keywordSuggestions(typed) : []
    }

    spacing: compact ? 2 : 4

    // Typed text belongs to the photo it was typed for, so another photo, or a restored catalog,
    // starts with an empty field.
    onPhotoChanged: clear()
    function clear() {
        input.clear()
        error = ""
    }

    function errorText(result) {
        if (result === "")
            return ""
        if (result === "readOnly")
            return qsTr("Not saved: the catalog can't be changed right now.")
        if (result === "missing")
            return qsTr("Not saved: the photo is no longer in the library.")
        return qsTr("Not saved: a keyword can be at most 256 characters, on one line.")
    }

    function add(text) {
        const result = backend.addKeyword(text, photo)
        error = errorText(result)
        if (result === "")
            input.clear()
    }
    // A keyword as shown: a name holding "|" from before the tree (issue #236) without its mark.
    function shown(keyword) {
        return keyword.replace("\u001f", "")
    }
    // Completes the keyword being typed with suggestion and adds everything typed.
    function complete(suggestion) {
        const cut = Math.max(input.text.lastIndexOf(","), input.text.lastIndexOf("،"))
        add(input.text.slice(0, cut + 1) + "," + suggestion)
        input.forceActiveFocus()
    }
    // reason says what removed it, a key or the mouse, so that only a key brings up the focus ring.
    function remove(name, index, reason) {
        const result = backend.removeKeyword(name, photo)
        error = errorText(result)
        if (result === "")
            Qt.callLater(focusChip, index, reason)
    }
    // Focuses the chip now at index, or the one before it, or the field when none is left.
    function focusChip(index, reason) {
        const count = chips.count
        const chip = count > 0 ? chips.itemAt(Math.min(index, count - 1)) : null
        if (chip)
            chip.forceActiveFocus(reason)
        else
            input.forceActiveFocus()
    }

    Flow {
        objectName: "keywordChips"
        Layout.fillWidth: true
        visible: chips.count > 0
        spacing: 4
        Repeater {
            id: chips
            model: keywordEditor.keywords
            delegate: Control {
                id: chip
                required property string modelData
                required property int index
                objectName: "keywordChip-" + modelData
                activeFocusOnTab: true
                focusPolicy: Qt.TabFocus
                enabled: keywordEditor.canEdit
                leftPadding: 8
                rightPadding: 2
                topPadding: 0
                bottomPadding: 0
                Accessible.role: Accessible.Button
                Accessible.name: qsTr("Keyword %1").arg(keywordEditor.shown(modelData))
                Accessible.description: qsTr("Press Delete to remove it.")
                Accessible.onPressAction: keywordEditor.remove(modelData, index, Qt.TabFocusReason)
                Keys.onPressed: function(event) {
                    if (event.key === Qt.Key_Delete || event.key === Qt.Key_Backspace) {
                        keywordEditor.remove(chip.modelData, chip.index, Qt.TabFocusReason)
                        event.accepted = true
                    }
                }
                background: Rectangle {
                    radius: height / 2
                    color: !chip.enabled ? theme.surface.clear : chip.hovered ? theme.surface.hover : theme.surface.card
                    readonly property bool ringed: chip.activeFocus && theme.focusVisible
                    border.color: ringed ? theme.focus.ring : chip.enabled ? theme.border.control : theme.border.disabled
                    border.width: ringed ? theme.focus.width : 1
                    FeedbackBehavior on color {}
                }
                contentItem: RowLayout {
                    spacing: 0
                    Label {
                        text: keywordEditor.shown(chip.modelData)
                        textFormat: Text.PlainText
                        elide: Text.ElideRight
                        Layout.maximumWidth: keywordEditor.width - 40
                    }
                    IconButton {
                        objectName: "removeKeyword-" + chip.modelData
                        iconName: "close"
                        focusPolicy: Qt.NoFocus
                        Accessible.name: qsTr("Remove keyword %1").arg(keywordEditor.shown(chip.modelData))
                        onClicked: keywordEditor.remove(chip.modelData, chip.index, Qt.MouseFocusReason)
                    }
                }
            }
        }
    }

    AppTextField {
        id: input
        objectName: "keywordInput"
        Layout.fillWidth: true
        enabled: keywordEditor.canEdit
        horizontalAlignment: Text.AlignLeft
        placeholderText: qsTr("Add keywords")
        Accessible.name: qsTr("Add keywords")
        Accessible.description: keywordEditor.error || qsTr("Separate several keywords with commas.")
        onAccepted: keywordEditor.add(text)
        onTextChanged: keywordEditor.error = ""
        // Backspace in the empty field reaches the last chip, as in other chip inputs.
        Keys.onPressed: function(event) {
            if (event.key === Qt.Key_Backspace && text === "" && chips.count > 0) {
                keywordEditor.focusChip(chips.count - 1, Qt.TabFocusReason)
                event.accepted = true
            }
        }
    }

    Flow {
        objectName: "keywordSuggestions"
        Layout.fillWidth: true
        visible: keywordEditor.suggestions.length > 0
        spacing: 4
        Repeater {
            model: keywordEditor.suggestions
            delegate: ActionButton {
                required property string modelData
                horizontalPadding: 8
                objectName: "keywordSuggestion-" + modelData
                text: keywordEditor.shown(modelData)
                focusPolicy: Qt.StrongFocus
                Accessible.name: qsTr("Add keyword %1").arg(keywordEditor.shown(modelData))
                onClicked: keywordEditor.complete(modelData)
            }
        }
    }

    Label {
        objectName: "keywordError"
        Layout.fillWidth: true
        visible: keywordEditor.error !== ""
        wrapMode: Text.Wrap
        color: theme.accent
        horizontalAlignment: Text.AlignLeft
        text: keywordEditor.error
    }
}
