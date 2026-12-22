import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A list in a side panel to choose one entry from (issue #254), such as the library's folders. It is
// one stop for Tab: the arrows move in it, and Enter or Space chooses. Long lists scroll in place.
ListView {
    id: list
    // The entries, each with an id, the text to show, and where it helps a detail after it and a
    // fuller accessible name; and the id of the chosen one.
    property var entries: []
    property string chosen: ""
    signal chose(int index)

    function choose(index) {
        if (index >= 0 && index < entries.length && enabled)
            chose(index)
    }

    Layout.fillWidth: true
    Layout.preferredHeight: Math.min(contentHeight, 220)
    visible: entries.length > 0
    clip: true
    boundsBehavior: Flickable.StopAtBounds
    activeFocusOnTab: true
    readonly property bool ringed: activeFocus && theme.focusVisible
    keyNavigationEnabled: true
    highlightMoveDuration: 0
    // The rows are made again only for entries that differ, so a click or the keyboard's place in the
    // list outlives a signal that changed none of them.
    property string made: ""
    function sync() {
        const now = JSON.stringify(entries)
        if (now === made)
            return
        const place = model?.[currentIndex]?.id
        made = now
        model = entries
        const row = entries.findIndex(entry => entry.id === (place ?? chosen))
        currentIndex = row >= 0 ? row : showChosen()
    }
    function showChosen() { return Math.max(0, entries.findIndex(entry => entry.id === chosen)) }
    onEntriesChanged: sync()
    onChosenChanged: currentIndex = showChosen()
    Component.onCompleted: sync()
    ScrollBar.vertical: AppScrollBar {}
    Accessible.role: Accessible.List
    Keys.onReturnPressed: choose(currentIndex)
    Keys.onEnterPressed: choose(currentIndex)
    Keys.onSpacePressed: choose(currentIndex)

    delegate: ItemDelegate {
        id: row
        required property int index
        required property var modelData
        readonly property bool isChosen: modelData.id === list.chosen
        width: ListView.view ? ListView.view.width : implicitWidth
        height: 28
        padding: 0
        leftPadding: theme.spacing.m
        rightPadding: theme.spacing.m
        focusPolicy: Qt.NoFocus
        text: modelData.text
        Accessible.name: modelData.name ?? modelData.text
        Accessible.selected: isChosen
        onClicked: {
            list.currentIndex = index
            list.choose(index)
        }
        background: Rectangle {
            radius: theme.radii.control
            color: !row.enabled ? theme.surface.clear : row.pressed ? theme.surface.pressed
                : row.hovered ? theme.surface.hover
                : row.isChosen ? theme.surface.selected : theme.surface.clear
            border.width: list.ringed && list.currentIndex === row.index ? theme.focus.width : 0
            border.color: theme.focus.ring
            FeedbackBehavior on color {}
        }
        contentItem: RowLayout {
            spacing: theme.spacing.m
            Label {
                Layout.fillWidth: detail.text === ""
                Layout.maximumWidth: row.availableWidth
                text: row.text
                textFormat: Text.PlainText
                elide: Text.ElideRight
                color: !row.enabled ? theme.text.disabled : row.isChosen ? theme.accent : theme.text.primary
            }
            Label {
                id: detail
                Layout.fillWidth: true
                visible: text !== ""
                text: row.modelData.detail ?? ""
                textFormat: Text.PlainText
                elide: Text.ElideLeft
                color: row.enabled ? theme.text.secondary : theme.text.disabled
                font.pixelSize: theme.fontSize.label
            }
        }
    }
}
