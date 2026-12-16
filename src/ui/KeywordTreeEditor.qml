pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The catalog's keyword tree and keyword sets (issue #236): the tree indented by depth, a field that
// adds a keyword by its path ("Places|Canada|Edmonton"), and the selected keyword's rename and move.
// A keyword set is made from a name and comma-separated keywords, and its button adds them all to the
// shown photo in one click. Changes are saved at once and aren't part of the adjustment undo history;
// a photo's keywords follow a rename or move.
ColumnLayout {
    id: treeEditor
    // The key of the photo shown, which applyKeywordSet takes.
    required property string photo
    // The catalog can be changed now; canApply adds that a photo is shown.
    required property bool canChange
    required property bool canApply
    property bool compact: false
    property var tree: []
    property var sets: []
    property string selectedPath: ""
    // Why the last change did nothing, in plain words.
    property string error: ""
    readonly property var selectedKeyword: tree.find(keyword => keyword.path === selectedPath) ?? null
    readonly property bool editingText: newPath.activeFocus || renameInput.activeFocus || setName.activeFocus
                                        || setKeywords.activeFocus
    // Where the selected keyword can go: the top level, or any keyword but itself and its own children.
    readonly property var moveTargets: {
        const targets = [{ label: qsTr("Top level"), path: "" }]
        const own = selectedPath.toLowerCase()
        for (const keyword of tree) {
            const key = keyword.path.toLowerCase()
            // A name holding "|" from before the tree, marked with U+001F, can't take children.
            if (own !== "" && key !== own && !key.startsWith(own + "|") && !key.startsWith("\u001f"))
                targets.push({ label: treeEditor.shown(keyword.path), path: keyword.path })
        }
        return targets
    }

    spacing: compact ? 2 : 4

    Component.onCompleted: refresh()
    // A change here, a photo's keywords, another photo, or another catalog can all change the tree.
    Connections {
        target: backend
        function onMetadataChanged() { treeEditor.refresh() }
        function onChanged() { treeEditor.refresh() }
        function onCatalogChanged() { treeEditor.refresh() }
        function onCatalogRestored() { treeEditor.clear() }
    }

    // Replaces the lists only when they changed, so the rows, and the one with focus, stay.
    function refresh() {
        const nextTree = backend.keywordTree()
        if (JSON.stringify(nextTree) !== JSON.stringify(tree))
            tree = nextTree
        const nextSets = backend.keywordSets()
        if (JSON.stringify(nextSets) !== JSON.stringify(sets))
            sets = nextSets
        if (selectedPath !== "" && !selectedKeyword)
            selectedPath = ""
    }
    function clear() {
        newPath.clear()
        setName.clear()
        setKeywords.clear()
        selectedPath = ""
        error = ""
        refresh()
    }
    // A keyword path as shown: a name holding "|" from before the tree (issue #236) without its mark.
    function shown(path) {
        return path.replace("\u001f", "")
    }
    function select(path) {
        selectedPath = path
        renameInput.text = selectedKeyword ? selectedKeyword.name : ""
        error = ""
    }
    // Selects the keyword at path after a change, whatever case the catalog kept it in.
    function follow(path) {
        refresh()
        const key = path.toLowerCase()
        const found = tree.find(keyword => keyword.path.toLowerCase() === key)
        select(found ? found.path : "")
    }

    function errorText(result, action) {
        switch (result) {
        case "": return ""
        case "readOnly": return qsTr("Not saved: the catalog can't be changed right now.")
        case "missing":
            return action === "apply" ? qsTr("Not added: the photo or the keyword set is no longer in the catalog.")
                                      : qsTr("Not saved: that keyword is no longer in the catalog.")
        case "taken":
            return action === "move" ? qsTr("Not moved: a keyword with that name is already there.")
                                     : qsTr("Not renamed: a keyword with that name is already there.")
        case "invalid":
            if (action === "move")
                return qsTr("Not moved: a keyword can't go under itself or one of its own keywords.")
            if (action === "rename")
                return qsTr("Not renamed: a name can't be blank, contain \"|\", or be longer than 256 characters.")
            if (action === "set")
                return qsTr("Not saved: a keyword set needs a name and at least one keyword of at most 256 characters, on one line.")
            return qsTr("Not saved: a keyword can be at most 256 characters, on one line.")
        default: return qsTr("Not saved: the change couldn't be made.")
        }
    }

    function create() {
        const result = backend.createKeyword(newPath.text)
        error = errorText(result, "create")
        if (result === "") {
            follow(newPath.text.split("|").map(part => part.trim()).join("|"))
            newPath.clear()
        }
    }
    function rename() {
        const keyword = selectedKeyword
        if (!keyword)
            return
        const result = backend.renameKeyword(keyword.path, renameInput.text)
        error = errorText(result, "rename")
        if (result === "")
            follow((keyword.parent !== "" ? keyword.parent + "|" : "") + renameInput.text.trim())
    }
    function move() {
        const keyword = selectedKeyword
        const target = moveTarget.currentValue ?? ""
        if (!keyword)
            return
        const result = backend.moveKeyword(keyword.path, target)
        error = errorText(result, "move")
        if (result === "")
            follow((target !== "" ? target + "|" : "") + keyword.name)
    }
    function createSet() {
        const result = backend.createKeywordSet(setName.text, setKeywords.text)
        if (result === "readOnly" || result === "invalid") {
            error = errorText(result, "set")
            return
        }
        error = ""
        setName.clear()
        setKeywords.clear()
        refresh()
    }
    function applySet(id) {
        error = errorText(backend.applyKeywordSet(id, photo), "apply")
    }

    Label {
        Layout.fillWidth: true
        visible: treeEditor.tree.length === 0
        wrapMode: Text.Wrap
        opacity: 0.8
        horizontalAlignment: Text.AlignLeft
        text: qsTr("No keywords yet.")
    }
    Column {
        objectName: "keywordTree"
        Layout.fillWidth: true
        Repeater {
            model: treeEditor.tree
            delegate: ItemDelegate {
                id: row
                required property var modelData
                readonly property bool selected: modelData.path === treeEditor.selectedPath
                objectName: "keywordTreeRow-" + modelData.path
                width: parent ? parent.width : implicitWidth
                leftPadding: 8 + modelData.depth * 16
                topPadding: treeEditor.compact ? 2 : 4
                bottomPadding: treeEditor.compact ? 2 : 4
                focusPolicy: Qt.StrongFocus
                highlighted: selected
                text: modelData.name
                Accessible.role: Accessible.ListItem
                Accessible.name: modelData.depth > 0 ? qsTr("Keyword %1, in %2").arg(modelData.name).arg(modelData.parent)
                                                    : qsTr("Keyword %1").arg(modelData.name)
                Accessible.selected: selected
                Accessible.onPressAction: treeEditor.select(modelData.path)
                onClicked: treeEditor.select(modelData.path)
                Keys.onReturnPressed: treeEditor.select(modelData.path)
                Keys.onEnterPressed: treeEditor.select(modelData.path)
                contentItem: Label {
                    text: row.text
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    horizontalAlignment: Text.AlignLeft
                    font.bold: row.selected
                }
                background: Rectangle {
                    radius: theme.radius
                    color: row.selected || row.hovered
                           ? Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, row.selected ? 0.14 : 0.06))
                           : "transparent"
                    border.color: row.activeFocus ? theme.accent : "transparent"
                    border.width: row.activeFocus ? 2 : 0
                }
            }
        }
    }

    TextField {
        id: newPath
        objectName: "keywordTreeNewPath"
        Layout.fillWidth: true
        enabled: treeEditor.canChange
        horizontalAlignment: Text.AlignLeft
        placeholderText: qsTr("New keyword, such as Places|Canada|Edmonton")
        Accessible.name: qsTr("New keyword path")
        Accessible.description: qsTr("Separate a keyword from its parents with |. Press Return to add it.")
        onAccepted: treeEditor.create()
        onTextChanged: treeEditor.error = ""
    }
    ActionButton {
        objectName: "keywordTreeCreate"
        enabled: treeEditor.canChange && newPath.text.trim() !== ""
        text: qsTr("Add to tree")
        Accessible.name: qsTr("Add keyword to tree")
        onClicked: treeEditor.create()
    }

    // The selected keyword's rename and move.
    Label {
        Layout.fillWidth: true
        horizontalAlignment: Text.AlignLeft
        opacity: 0.8
        textFormat: Text.PlainText
        elide: Text.ElideRight
        text: treeEditor.selectedKeyword ? qsTr("Selected: %1").arg(treeEditor.shown(treeEditor.selectedPath))
                                         : qsTr("Select a keyword above to rename or move it.")
    }
    RowLayout {
        Layout.fillWidth: true
        TextField {
            id: renameInput
            objectName: "keywordTreeRenameInput"
            Layout.fillWidth: true
            enabled: treeEditor.canChange && treeEditor.selectedKeyword !== null
            horizontalAlignment: Text.AlignLeft
            placeholderText: qsTr("New name")
            Accessible.name: qsTr("New name for the selected keyword")
            Accessible.description: qsTr("Press Return to rename it.")
            onAccepted: treeEditor.rename()
        }
        ActionButton {
            objectName: "keywordTreeRename"
            enabled: renameInput.enabled
            text: qsTr("Rename")
            Accessible.name: qsTr("Rename the selected keyword")
            onClicked: treeEditor.rename()
        }
    }
    RowLayout {
        Layout.fillWidth: true
        ComboBox {
            id: moveTarget
            objectName: "keywordTreeMoveTarget"
            Layout.fillWidth: true
            enabled: treeEditor.canChange && treeEditor.selectedKeyword !== null
            model: treeEditor.moveTargets
            textRole: "label"
            valueRole: "path"
            Accessible.name: qsTr("Move the selected keyword under")
            Accessible.description: qsTr("Press Return to move it.")
            // Return moves when the list is closed; with the list open it picks the entry, as usual.
            Keys.onPressed: function(event) {
                if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter) && !popup.visible) {
                    treeEditor.move()
                    event.accepted = true
                }
            }
        }
        ActionButton {
            objectName: "keywordTreeMove"
            enabled: moveTarget.enabled
            text: qsTr("Move")
            Accessible.name: qsTr("Move the selected keyword")
            onClicked: treeEditor.move()
        }
    }

    Label {
        Layout.fillWidth: true
        Layout.topMargin: treeEditor.compact ? 4 : 8
        font.bold: true
        horizontalAlignment: Text.AlignLeft
        text: qsTr("Keyword sets")
    }
    // Each set's button adds its keywords to the shown photo.
    Flow {
        objectName: "keywordSets"
        Layout.fillWidth: true
        visible: treeEditor.sets.length > 0
        spacing: 4
        Repeater {
            model: treeEditor.sets
            delegate: ActionButton {
                required property var modelData
                objectName: "keywordSetApply-" + modelData.name
                enabled: treeEditor.canApply
                text: modelData.name
                Accessible.name: qsTr("Add keyword set %1").arg(modelData.name)
                Accessible.description: modelData.keywords.map(keyword => treeEditor.shown(keyword)).join(", ")
                onClicked: treeEditor.applySet(modelData.id)
            }
        }
    }
    TextField {
        id: setName
        objectName: "keywordSetName"
        Layout.fillWidth: true
        enabled: treeEditor.canChange
        horizontalAlignment: Text.AlignLeft
        placeholderText: qsTr("New keyword set name")
        Accessible.name: qsTr("New keyword set name")
        onAccepted: treeEditor.createSet()
        onTextChanged: treeEditor.error = ""
    }
    TextField {
        id: setKeywords
        objectName: "keywordSetKeywords"
        Layout.fillWidth: true
        enabled: treeEditor.canChange
        horizontalAlignment: Text.AlignLeft
        placeholderText: qsTr("Its keywords, separated by commas")
        Accessible.name: qsTr("Keywords of the new keyword set")
        Accessible.description: qsTr("Separate several keywords with commas. Press Return to create the set.")
        onAccepted: treeEditor.createSet()
        onTextChanged: treeEditor.error = ""
    }
    ActionButton {
        objectName: "keywordSetCreate"
        enabled: treeEditor.canChange && setName.text.trim() !== "" && setKeywords.text.trim() !== ""
        text: qsTr("Create keyword set")
        Accessible.name: text
        onClicked: treeEditor.createSet()
    }

    Label {
        objectName: "keywordTreeError"
        Layout.fillWidth: true
        visible: treeEditor.error !== ""
        wrapMode: Text.Wrap
        color: theme.accent
        horizontalAlignment: Text.AlignLeft
        textFormat: Text.PlainText
        text: treeEditor.error
        Accessible.role: Accessible.AlertMessage
        Accessible.name: text
    }
}
