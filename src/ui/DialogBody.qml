import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Only the rows scroll. Dialog keeps its title and button box outside this viewport.
Flickable {
    id: view
    default property alias rows: column.data
    implicitHeight: column.implicitHeight
    contentHeight: column.implicitHeight
    contentWidth: width
    clip: true
    boundsBehavior: Flickable.StopAtBounds
    ScrollBar.vertical: AppScrollBar { id: bar }

    // Where the view itself takes the keyboard to scroll, as in Help. Outside it, since it clips.
    readonly property FocusRing ring: FocusRing {
        parent: view.parent
        x: view.x - 6
        y: view.y - 6
        width: view.width + 12
        height: view.height + 12
        radius: theme.radii.control
        visible: view.activeFocus && view.visible && theme.focusVisible
    }

    readonly property ColumnLayout column: ColumnLayout {
        id: column
        parent: view.contentItem
        width: view.width - bar.width
    }

    function scrollBy(delta) {
        cancelFlick()
        contentY = Math.max(0, Math.min(contentHeight - height, contentY + delta))
    }

    // Include the whole row even when an editor inside a spin box takes focus.
    function revealFocus() {
        let row = Window.activeFocusItem
        while (row && row.parent !== column)
            row = row.parent
        if (!row)
            return
        if (row.y < contentY)
            scrollBy(row.y - contentY)
        else if (row.y + row.height > contentY + height)
            scrollBy(row.y + row.height - contentY - height)
    }

    Connections {
        target: view.Window.window
        function onActiveFocusItemChanged() { view.revealFocus() }
    }
    onHeightChanged: Qt.callLater(revealFocus)
    onVisibleChanged: if (visible) contentY = 0

    // Editors and explicit KeyNavigation bindings get first use of the arrows.
    function move(forward) {
        const focused = Window.activeFocusItem
        if (focused === view)
            scrollBy(forward ? 32 : -32)
        else if (focused)
            focused.nextItemInFocusChain(forward).forceActiveFocus(forward ? Qt.TabFocusReason : Qt.BacktabFocusReason)
    }

    Keys.priority: Keys.AfterItem
    Keys.onDownPressed: move(true)
    Keys.onUpPressed: move(false)
    Keys.onPressed: event => {
        if (event.key === Qt.Key_PageDown || event.key === Qt.Key_PageUp) {
            scrollBy((event.key === Qt.Key_PageDown ? 1 : -1) * height * 0.65)
            event.accepted = true
        }
    }
}
