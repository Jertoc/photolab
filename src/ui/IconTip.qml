import QtQuick
import QtQuick.Controls
import QtQuick.Templates as T

// The tooltip of a button without words: its accessible name, once the pointer rests on it or the
// keyboard reaches it. Pressing the button puts it away until then.
Item {
    id: tip
    required property T.AbstractButton control
    readonly property string text: control.Accessible.name
    property bool done: false
    readonly property bool wanted: control.hovered || control.activeFocus && theme.focusVisible
    onWantedChanged: done = false
    Connections {
        target: tip.control
        function onPressed() { tip.done = true }
        function onClicked() { tip.done = true }
    }
    ToolTip.text: text
    ToolTip.visible: wanted && !done && control.visible && text !== ""
    ToolTip.delay: 600
    ToolTip.timeout: 6000
    anchors.fill: parent
    // The button's name says it already.
    Accessible.ignored: true
}
