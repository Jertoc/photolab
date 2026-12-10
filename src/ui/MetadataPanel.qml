import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The Info tab: the selected photo's camera details, read from the file and cached in the catalog,
// and the fields the user can edit. The location stays hidden until asked for. Text is saved when
// a field loses focus or Return is pressed; it isn't part of the adjustment undo history.
ColumnLayout {
    id: info
    property bool compact: false

    // Both read on every changed (selected) and metadataChanged signal.
    readonly property var metadata: backend.selected >= 0 ? backend.metadata : ({})
    readonly property var source: backend.selected >= 0 ? backend.sourceMetadata : ({})
    readonly property bool canEdit: backend.selected >= 0 && backend.catalogEnabled && !backend.catalogTransfer
                                    && !backend.catalogLoadError
    property bool locationShown: false
    property string locationText: ""
    // A field has focus, so the window's single-key shortcuts stay off while typing.
    readonly property bool editingText: titleField.activeFocus || caption.activeFocus || creatorField.activeFocus
                                        || copyrightField.activeFocus || captureOverride.activeFocus

    readonly property string capturedText: {
        if (!info.source.capturedAt)
            return ""
        return info.source.utcOffset
            ? qsTr("%1 (UTC%2)").arg(info.source.capturedAt).arg(info.source.utcOffset)
            : qsTr("%1 (time zone unknown)").arg(info.source.capturedAt)
    }
    readonly property var details: [
        { label: qsTr("Captured"), value: info.capturedText },
        { label: qsTr("Camera"), value: info.source.camera ?? "" },
        { label: qsTr("Lens"), value: info.source.lens ?? "" },
        { label: qsTr("Focal length"), value: info.source.focalLength ?? "" },
        { label: qsTr("Aperture"), value: info.source.aperture ?? "" },
        { label: qsTr("Shutter"), value: info.source.shutter ?? "" },
        { label: qsTr("ISO"), value: info.source.iso ?? "" }
    ].filter(detail => detail.value !== "")

    // A new photo starts with its location hidden again.
    property int shownPhoto: backend.selected
    onShownPhotoChanged: hideLocation()

    function hideLocation() {
        locationShown = false
        locationText = ""
    }
    function showLocation() {
        locationText = backend.sourceLocation().text ?? ""
        locationShown = locationText !== ""
    }

    spacing: compact ? 2 : 4

    component SectionTitle: Label {
        Layout.fillWidth: true
        Layout.topMargin: info.compact ? 4 : 8
        font.bold: true
        horizontalAlignment: Text.AlignLeft
    }

    // One editable field: shows the saved value, and commits when editing finishes.
    component MetadataField: TextField {
        id: field
        required property string key
        property string label
        readonly property string stored: info.metadata[key] ?? ""
        property bool invalid: false
        Layout.fillWidth: true
        objectName: "metadataField-" + key
        enabled: info.canEdit
        text: stored
        maximumLength: 256
        horizontalAlignment: Text.AlignLeft
        placeholderText: label
        Accessible.name: label
        Accessible.description: invalid ? qsTr("Not saved: use the form 2024-06-15 14:30:45, optionally with +02:00") : ""
        onStoredChanged: { text = stored; invalid = false }
        onEditingFinished: {
            invalid = !backend.setMetadataField(key, text)
            if (!invalid)
                text = Qt.binding(() => field.stored)
        }
    }

    SectionTitle { text: qsTr("Camera details") }
    Label {
        Layout.fillWidth: true
        visible: info.details.length === 0
        wrapMode: Text.Wrap
        opacity: 0.8
        horizontalAlignment: Text.AlignLeft
        text: !info.source.cached ? qsTr("Details appear once the original has been read.")
            : !info.source.readOk ? qsTr("The file's metadata could not be read.")
            : qsTr("The file records no camera details.")
    }
    GridLayout {
        objectName: "sourceMetadataGrid"
        Layout.fillWidth: true
        columns: 2
        columnSpacing: 10
        rowSpacing: info.compact ? 0 : 2
        Repeater {
            model: info.details
            delegate: Label {
                required property var modelData
                required property int index
                Layout.row: index
                Layout.column: 0
                Layout.alignment: Qt.AlignTop
                opacity: 0.8
                horizontalAlignment: Text.AlignLeft
                text: modelData.label
            }
        }
        Repeater {
            model: info.details
            delegate: Label {
                required property var modelData
                required property int index
                Layout.row: index
                Layout.column: 1
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                horizontalAlignment: Text.AlignLeft
                text: modelData.value
                Accessible.name: modelData.label + ": " + modelData.value
            }
        }
    }

    // Coordinates are never shown by default: the photo only says that it has them.
    RowLayout {
        Layout.fillWidth: true
        visible: info.source.hasLocation ?? false
        Label {
            objectName: "locationRecorded"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            text: qsTr("Location recorded")
        }
        ActionButton {
            objectName: "revealLocation"
            text: info.locationShown ? qsTr("Hide") : qsTr("Show location")
            Accessible.name: info.locationShown ? qsTr("Hide location") : qsTr("Show location")
            onClicked: info.locationShown ? info.hideLocation() : info.showLocation()
        }
    }
    Label {
        objectName: "locationText"
        Layout.fillWidth: true
        visible: info.locationShown
        horizontalAlignment: Text.AlignLeft
        text: info.locationText
        textFormat: Text.PlainText
    }

    SectionTitle { text: qsTr("Description") }
    MetadataField { id: titleField; key: "title"; label: qsTr("Title") }
    TextArea {
        id: caption
        objectName: "metadataField-caption"
        readonly property string stored: info.metadata.caption ?? ""
        Layout.fillWidth: true
        Layout.minimumHeight: info.compact ? 48 : 72
        enabled: info.canEdit
        text: stored
        wrapMode: TextEdit.Wrap
        horizontalAlignment: Text.AlignLeft
        placeholderText: qsTr("Caption")
        Accessible.name: qsTr("Caption")
        onStoredChanged: text = stored
        onEditingFinished: {
            if (backend.setMetadataField("caption", text))
                text = Qt.binding(() => caption.stored)
        }
    }
    MetadataField { id: creatorField; key: "creator"; label: qsTr("Creator") }
    MetadataField { id: copyrightField; key: "copyright"; label: qsTr("Copyright") }
    MetadataField {
        id: captureOverride
        key: "captureOverride"
        label: qsTr("Capture time override")
        placeholderText: qsTr("Capture time override (2024-06-15 14:30)")
    }
    Label {
        Layout.fillWidth: true
        visible: captureOverride.invalid
        wrapMode: Text.Wrap
        color: theme.accent
        horizontalAlignment: Text.AlignLeft
        text: qsTr("Not saved: use the form 2024-06-15 14:30:45, optionally with +02:00")
    }

    SectionTitle {
        text: qsTr("Keywords")
        visible: (info.metadata.keywords ?? []).length > 0
    }
    Label {
        objectName: "metadataKeywords"
        Layout.fillWidth: true
        visible: (info.metadata.keywords ?? []).length > 0
        wrapMode: Text.Wrap
        horizontalAlignment: Text.AlignLeft
        textFormat: Text.PlainText
        text: (info.metadata.keywords ?? []).join(", ")
    }
}
