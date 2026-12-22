import QtQuick
import QtQuick.Controls

// The scrolling part of a side panel (issue #254), its rows in one item as wide as innerWidth. The
// scroll bar has a gutter of its own, beside the rows rather than over them.
ScrollView {
    id: scroll
    property real gutter: theme.spacing.l
    readonly property real innerWidth: availableWidth - gutter
    contentWidth: availableWidth
    clip: true
    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
    ScrollBar.vertical: AppScrollBar {
        parent: scroll
        x: scroll.width - width
        y: scroll.topPadding
        height: scroll.availableHeight
    }

    function showRow(row, bottom) {
        const flick = scroll.contentItem
        const top = row.mapToItem(flick.contentItem, 0, 0).y
        const end = bottom.mapToItem(flick.contentItem, 0, bottom.height).y
        if (top < flick.contentY)
            flick.contentY = Math.max(0, top)
        else if (end > flick.contentY + flick.height)
            flick.contentY = Math.min(top, end - flick.height)
    }
    // Keeps what the keyboard reached in sight; what was clicked already is.
    function reveal(focused) {
        let item = focused
        // A control, or another item that Tab stops at, such as the curve; not the text inside a field.
        while (item && item !== scroll && item.focusReason === undefined && !item.activeFocusOnTab)
            item = item.parent
        if (!item || item === scroll)
            return
        // An item that isn't a control doesn't say how it got the focus; a mouse is still pressing it.
        if (item.focusReason === undefined ? item.pressed === true
                : item.focusReason !== Qt.TabFocusReason && item.focusReason !== Qt.BacktabFocusReason)
            return
        let inside = item.parent
        while (inside && inside !== scroll)
            inside = inside.parent
        if (inside)
            showRow(item.caption ?? item, item)
    }
    Connections {
        target: scroll.Window.window
        function onActiveFocusItemChanged() { scroll.reveal(scroll.Window.activeFocusItem) }
    }
}
