import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The list of keyboard shortcuts.
AppDialog {
    id: help
    objectName: "help"
    title: qsTr("Keyboard shortcuts")
    implicitWidth: 370
    footer: DialogButtons {
        ActionButton { text: qsTr("Close"); onClicked: help.close() }
    }
    height: fittedHeight
    contentItem: DialogBody {
        focus: true
        activeFocusOnTab: true
        Repeater {
            model: [
                [qsTr("Library"), "G"], [qsTr("Develop, with the marked photos if any"), "D"],
                [qsTr("Switch between Library and Develop"), "Ctrl+L"],
                [qsTr("Show or hide the left panel"), "F7"], [qsTr("Show or hide the right panel"), "F8"],
                [qsTr("Show or hide the filmstrip"), "F6"],
                [qsTr("Expand or collapse Develop, Color, Effects, Info"), "Ctrl+1–4"],
                [qsTr("Expand or collapse Presets, Snapshots, Versions, History"), "Ctrl+5–8"],
                [qsTr("Expand or collapse Folders, Albums, Collections (Library)"), "Ctrl+1–3"],
                [qsTr("Open one photo (Library)"), qsTr("Double-click, Enter")], [qsTr("Back to the library"), "Esc"],
                [qsTr("Mark or unmark a photo (Library)"), qsTr("Click, Space")],
                [qsTr("Toggle Quick Collection membership"), "B"],
                [qsTr("Rate in the library"), "0–5"],
                [qsTr("Pick, reject, or clear flag in the library"), "P / X / U"],
                [qsTr("Import photos"), "Ctrl+O"], [qsTr("Export photo"), "Ctrl+S"],
                [qsTr("Export the photos the library shows"), "Ctrl+Shift+S"],
                [qsTr("Compare with original"), "Space"],
                [qsTr("Before and after side by side"), "Y"], [qsTr("Show the reference photo beside"), "Shift+Y"],
                [qsTr("Undo"), "Ctrl+Z"],
                [qsTr("Redo"), "Ctrl+Shift+Z"], [qsTr("Crop"), "C"],
                [qsTr("Apply crop"), "Enter"], [qsTr("Cancel crop"), "Esc"],
                [qsTr("Swap the crop's orientation"), "X"], [qsTr("Next crop guide"), "O"],
                [qsTr("Stop picking a point"), "Esc"],
                [qsTr("Rotate right"), "Ctrl+R"], [qsTr("Rotate left"), "Ctrl+Shift+R"],
                [qsTr("Copy settings"), "Ctrl+Shift+C"], [qsTr("Paste settings"), "Ctrl+Shift+V"],
                [qsTr("Next of Develop, Color, and Effects"), "E"], [qsTr("Show clipping"), "J"],
                [qsTr("Show the mask overlay (Masks)"), "O"],
                [qsTr("Smaller or larger brush (brush mask)"), "[ / ]"],
                [qsTr("Smaller or larger spot (Retouch)"), "[ / ]"],
                [qsTr("Delete the chosen spot (Retouch)"), "Delete"],
                [qsTr("Visualize spots (Retouch)"), "A"],
                [qsTr("Move the focused mask handle, box corner, or spot"), qsTr("Arrows, Shift+Arrows")],
                [qsTr("Select the object in the box (focused corner)"), "Enter"],
                [qsTr("Cancel the object's box (Masks)"), "Esc"],
                [qsTr("Quit"), "Q"], [qsTr("Keyboard shortcuts"), "?"]
            ]
            delegate: RowLayout {
                Layout.fillWidth: true
                required property var modelData
                Label { Layout.fillWidth: true; wrapMode: Text.Wrap; text: parent.modelData[0] }
                Label { text: parent.modelData[1]; color: theme.accent }
            }
        }
    }
}
