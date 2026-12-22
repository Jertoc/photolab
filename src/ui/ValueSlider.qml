import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A labelled slider with its value beside the label, which can be typed (issue #254). A drag, a typed
// number, and a double-click, which resets the slider to its default, are each one undo step: moved
// changes the value, as often as it likes, and finished ends the step.
ColumnLayout {
    id: control
    property string label: ""
    // The slider's accessible name, where the label alone wouldn't say enough.
    property string accessibleName: label
    property string description: ""
    // A colour before the label, for the ranges of the colour mixer.
    property color swatch: theme.surface.clear
    property string sliderName: ""
    property string valueName: ""
    property bool editable: true
    property bool compact: false

    property real from: 0
    property real to: 100
    property real stepSize: 1
    property real value: 0
    property real defaultValue: 0
    // The least difference between two values; the slider's own steps may be larger.
    property real precision: 1
    // The number shown is value * displayScale + offset, with so many decimals, in the unit.
    property real displayScale: 1
    property real offset: 0
    property int decimals: 0
    property string unit: "%1"
    // What goes between the label and the value, such as a button.
    default property alias extras: extraRow.data

    signal moved(real value)
    signal finished()

    function plainText(value) { return (value * displayScale + offset).toFixed(decimals) }
    function shownText(value) {
        return unit.arg((value * displayScale + offset).toLocaleString(Qt.locale(), 'f', decimals))
    }
    function limited(value) {
        return Math.max(from, Math.min(to, Math.round(value / precision) * precision))
    }
    // One step to value, after whatever step was under way.
    function setTo(value) {
        control.finished()
        if (Math.abs(value - control.value) < precision / 2)
            return
        control.moved(value)
        control.finished()
    }
    function setTyped(typed) {
        const number = typed.trim() === "" ? NaN : Number(typed)
        if (isFinite(number))
            setTo(limited((number - offset) / displayScale))
    }
    // The first click of a double-click may have moved the slider: its step is still open, so the
    // reset is part of it.
    function reset() {
        settle.stop()
        control.moved(limited(defaultValue))
        control.finished()
    }

    Layout.fillWidth: true
    spacing: 0

    RowLayout {
        id: header
        Layout.fillWidth: true
        spacing: theme.spacing.s
        Rectangle {
            visible: control.swatch.a > 0
            Layout.preferredWidth: 10
            Layout.preferredHeight: 10
            radius: width / 2
            color: control.swatch
        }
        Label {
            Layout.fillWidth: true
            text: control.label
            elide: Text.ElideRight
        }
        RowLayout {
            id: extraRow
            visible: children.length > 0
        }
        NumberField {
            objectName: control.valueName
            // As wide as the longest value, so it stays put while the value changes.
            Layout.preferredWidth: Math.ceil(Math.max(lowest.advanceWidth, highest.advanceWidth))
                                   + leftPadding + rightPadding + theme.spacing.s
            Layout.preferredHeight: control.compact ? 20 : 24
            enabled: control.editable
            shown: control.shownText(control.value)
            plain: control.plainText(control.value)
            Accessible.name: qsTr("%1 value").arg(control.accessibleName)
            onCommitted: typed => control.setTyped(typed)
            onDone: slider.forceActiveFocus(Qt.OtherFocusReason)
            TextMetrics { id: lowest; font: slider.font; text: control.shownText(control.from) }
            TextMetrics { id: highest; font: slider.font; text: control.shownText(control.to) }
        }
    }
    AppSlider {
        id: slider
        // Comes into sight with the slider when the keyboard reaches it.
        readonly property Item caption: header
        objectName: control.sliderName
        Layout.fillWidth: true
        Layout.preferredHeight: control.compact ? 18 : 26
        from: control.from
        to: control.to
        stepSize: control.stepSize
        value: control.value
        enabled: control.editable
        Accessible.name: control.accessibleName
        Accessible.description: control.description
        onMoved: {
            control.moved(value)
            if (!pressed)
                control.finished()
        }
        // A click's step stays open until it can't become a double-click.
        property bool tapped: false
        onPressedChanged: {
            if (pressed)
                return
            if (tapped)
                settle.restart()
            else
                control.finished()
            tapped = false
        }
        TapHandler {
            // Ahead of the slider's own release, which is why the reset waits for it.
            onTapped: slider.tapped = true
            onDoubleTapped: Qt.callLater(control.reset)
        }
        // Another control has the focus: this click is done, and must not end that one's step later.
        onActiveFocusChanged: {
            if (!activeFocus && settle.running) {
                settle.stop()
                control.finished()
            }
        }
        Timer {
            id: settle
            interval: Application.styleHints.mouseDoubleClickInterval
            onTriggered: control.finished()
        }
    }
}
