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
                                        || keywordEditor.editingText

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

    // The key of the photo shown, which setMetadataField takes.
    readonly property string photo: info.metadata.photo ?? ""
    readonly property var fields: [titleField, caption, creatorField, copyrightField, captureOverride]

    // On another photo, text typed but not yet committed is saved to the photo it was typed for,
    // never to the new one, and the location is hidden again.
    onPhotoChanged: {
        hideLocation()
        for (const field of fields) {
            commit(field)
            sync(field)
        }
    }
    Component.onCompleted: {
        for (const field of fields)
            sync(field)
    }
    // A restore replaces the catalog, and a photo there can have the same key. Text left in a field,
    // for example one refused while the restore ran, belonged to the catalog that was replaced, so
    // it is discarded rather than ever committed to the restored one.
    Connections {
        target: backend
        function onCatalogRestored() { info.discardTypedText() }
    }
    function discardTypedText() {
        hideLocation()
        for (const field of fields)
            sync(field)
        keywordEditor.clear()
    }

    // Shows the stored value of the photo now shown.
    function sync(field) {
        field.photoKey = info.photo
        field.synced = field.stored
        field.text = field.stored
        field.error = ""
    }
    // Saves the field's text to the photo it was typed for, or shows why it wasn't saved.
    function commit(field) {
        if (field.text === field.synced)
            return
        const result = backend.setMetadataField(field.key, field.text, field.photoKey)
        field.error = errorText(field.key, result)
        if (result === "" && field.photoKey === info.photo)
            sync(field)
    }
    function errorText(key, result) {
        if (result === "")
            return ""
        if (result === "readOnly")
            return qsTr("Not saved: the catalog can't be changed right now.")
        if (result === "missing")
            return qsTr("Not saved: the photo is no longer in the library.")
        return key === "captureOverride"
            ? qsTr("Not saved: use the form 2024-06-15 14:30:45, optionally with +02:00")
            : qsTr("Not saved: this value can't be stored.")
    }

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

    // One editable line: shows the saved value, and commits when editing finishes. photoKey, synced,
    // and error are kept by sync and commit above.
    component MetadataField: TextField {
        id: field
        required property string key
        property string label
        readonly property string stored: info.metadata[key] ?? ""
        property string photoKey
        property string synced
        property string error
        Layout.fillWidth: true
        objectName: "metadataField-" + key
        enabled: info.canEdit
        maximumLength: 256
        horizontalAlignment: Text.AlignLeft
        placeholderText: label
        Accessible.name: label
        Accessible.description: error
        // A value saved or loaded meanwhile replaces the text unless the user has changed it.
        onStoredChanged: if (text === synced) info.sync(field)
        onEditingFinished: info.commit(field)
    }
    // Why the field above it wasn't saved.
    component FieldError: Label {
        required property Item field
        objectName: "metadataError-" + field.key
        Layout.fillWidth: true
        visible: field.error !== ""
        wrapMode: Text.Wrap
        color: theme.accent
        horizontalAlignment: Text.AlignLeft
        text: field.error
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
    // Where the fields came from at import. Read-only: writing a sidecar is a separate action.
    Label {
        objectName: "sidecarStatus"
        Layout.fillWidth: true
        visible: text !== ""
        wrapMode: Text.Wrap
        opacity: 0.8
        horizontalAlignment: Text.AlignLeft
        textFormat: Text.PlainText
        text: info.metadata.sidecar === "read"
              ? (info.metadata.sidecarName ? qsTr("Read from sidecar %1").arg(info.metadata.sidecarName)
                                           : qsTr("Read from sidecar"))
              : info.metadata.sidecar === "unreadable" ? qsTr("Sidecar unreadable")
              : info.metadata.sidecar === "none" ? qsTr("No sidecar") : ""
    }
    MetadataField { id: titleField; key: "title"; label: qsTr("Title") }
    FieldError { field: titleField }
    TextArea {
        id: caption
        readonly property string key: "caption"
        readonly property string stored: info.metadata.caption ?? ""
        property string photoKey
        property string synced
        property string error
        objectName: "metadataField-caption"
        Layout.fillWidth: true
        Layout.minimumHeight: info.compact ? 48 : 72
        enabled: info.canEdit
        wrapMode: TextEdit.Wrap
        horizontalAlignment: Text.AlignLeft
        placeholderText: qsTr("Caption")
        Accessible.name: qsTr("Caption")
        Accessible.description: error
        onStoredChanged: if (text === synced) info.sync(caption)
        onEditingFinished: info.commit(caption)
    }
    FieldError { field: caption }
    MetadataField { id: creatorField; key: "creator"; label: qsTr("Creator") }
    FieldError { field: creatorField }
    MetadataField { id: copyrightField; key: "copyright"; label: qsTr("Copyright") }
    FieldError { field: copyrightField }
    MetadataField {
        id: captureOverride
        key: "captureOverride"
        label: qsTr("Capture time override")
        placeholderText: qsTr("Capture time override (2024-06-15 14:30)")
    }
    FieldError { field: captureOverride }

    SectionTitle { text: qsTr("Keywords") }
    KeywordEditor {
        id: keywordEditor
        objectName: "keywordEditor"
        Layout.fillWidth: true
        photo: info.photo
        keywords: info.metadata.keywords ?? []
        canEdit: info.canEdit
        compact: info.compact
    }
}
