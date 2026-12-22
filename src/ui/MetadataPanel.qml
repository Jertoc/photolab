import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The Info section: the selected photo's camera details, read from the file and cached in the catalog,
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
    readonly property bool editingText: fields.some(field => field.activeFocus)
                                        || keywordEditor.editingText || keywordTreeEditor.editingText
    // Asks the window to show the metadata presets for the photo shown (issue #235).
    signal showMetadataPresets()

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
    readonly property var fields: [titleField, caption, creatorField, copyrightField, captureOverride,
        headlineField, jobIdField, instructionsField, creditField, sourceField, usageTermsField,
        sublocationField, cityField, stateField, countryField,
        contactAddressField, contactCityField, contactRegionField, contactPostalCodeField, contactCountryField,
        contactPhoneField, contactEmailField, contactWebsiteField]

    // On another photo, text typed but not yet committed is saved to the photo it was typed for,
    // never to the new one, and the location is hidden again.
    onPhotoChanged: {
        clearDialog.close()
        hideLocation()
        sidecarMessage = ""
        // Another photo can be in conflict too; its overwrite must be confirmed on its own.
        conflictBanner.confirming = false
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
        // A write runs on a worker; its result is shown only for the photo it was for.
        function onSidecarWriteFinished(photo, result, languages, sha256) {
            if (photo !== info.photo)
                return
            if (result === "otherLanguages") {
                clearDialog.languages = languages
                clearDialog.sha256 = sha256
                clearDialog.open()
            } else {
                info.sidecarMessage = info.sidecarText(result)
            }
        }
    }
    function discardTypedText() {
        clearDialog.close()
        hideLocation()
        sidecarMessage = ""
        conflictBanner.confirming = false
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

    // Why the last sidecar action on the photo shown did nothing; cleared for another photo.
    property string sidecarMessage: ""
    // Saves typed text first, so the sidecar holds what the fields show.
    function writeSidecar(overwrite) {
        for (const field of fields)
            commit(field)
        const result = overwrite ? backend.overwriteSidecar(info.photo) : backend.writeSidecar(info.photo)
        sidecarMessage = result === "started" ? "" : sidecarText(result)
    }
    function loadSidecar() {
        const result = backend.loadSidecar(info.photo)
        sidecarMessage = result === "none" ? qsTr("Not loaded: there is no sidecar.")
            : result === "unreadable" ? qsTr("Not loaded: the sidecar can't be read.")
            : result === "readOnly" || result === "busy" ? qsTr("Not loaded: the catalog can't be changed right now.")
            : sidecarText(result)
    }
    function sidecarText(result) {
        switch (result) {
        case "": case "conflict": return ""
        case "readOnly": case "busy": return qsTr("Not written: the catalog can't be changed right now.")
        case "missing": return qsTr("Not written: the photo is no longer in the library.")
        case "virtualCopy": return qsTr("Not written: a virtual copy shares its original's sidecar.")
        case "offline": return qsTr("Not written: the original isn't at its saved location.")
        case "symlink": return qsTr("Not written: the sidecar is a symbolic link.")
        case "notRegular": return qsTr("Not written: the sidecar isn't a regular file.")
        case "original": return qsTr("Not written: the sidecar's name refers to the original photo.")
        case "malformed": return qsTr("Not written: the sidecar isn't valid XMP, so Photo Lab won't replace it.")
        case "cantMergeSafely": return qsTr("Not written: the sidecar holds content Photo Lab can't keep safely.")
        case "tooLarge": return qsTr("Not written: the sidecar is larger than 8 MiB.")
        case "readOnlyFile": return qsTr("Not written: the sidecar is read-only.")
        default: return qsTr("The sidecar couldn't be written.")
        }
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
        font.weight: theme.fontWeight.strong
        horizontalAlignment: Text.AlignLeft
    }

    // One editable line: shows the saved value, and commits when editing finishes. photoKey, synced,
    // and error are kept by sync and commit above.
    component MetadataField: AppTextField {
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
    // Several lines, as the caption: the IPTC instructions, usage terms, and contact address (issue #235).
    component MetadataArea: AppTextArea {
        id: area
        required property string key
        property string label
        readonly property string stored: info.metadata[key] ?? ""
        property string photoKey
        property string synced
        property string error
        objectName: "metadataField-" + key
        Layout.fillWidth: true
        Layout.minimumHeight: info.compact ? 40 : 56
        enabled: info.canEdit
        wrapMode: TextEdit.Wrap
        horizontalAlignment: Text.AlignLeft
        placeholderText: label
        Accessible.name: label
        Accessible.description: error
        onStoredChanged: if (text === synced) info.sync(area)
        onEditingFinished: info.commit(area)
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
        color: theme.text.secondary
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
                color: theme.text.secondary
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
    // Where the fields came from, or that they were written. Writing is the explicit action below.
    Label {
        objectName: "sidecarStatus"
        Layout.fillWidth: true
        visible: text !== ""
        wrapMode: Text.Wrap
        color: theme.text.secondary
        horizontalAlignment: Text.AlignLeft
        textFormat: Text.PlainText
        text: info.metadata.sidecar === "read"
              ? (info.metadata.sidecarName ? qsTr("Read from sidecar %1").arg(info.metadata.sidecarName)
                                           : qsTr("Read from sidecar"))
              : info.metadata.sidecar === "written"
              ? (info.metadata.sidecarName ? qsTr("Written to sidecar %1").arg(info.metadata.sidecarName)
                                           : qsTr("Written to sidecar"))
              : info.metadata.sidecar === "unreadable" ? qsTr("Sidecar unreadable")
              : info.metadata.sidecar === "none" ? qsTr("No sidecar") : ""
    }
    // A write found a sidecar Photo Lab hadn't read or written, and wrote nothing. Overwriting asks
    // a second time.
    Rectangle {
        id: conflictBanner
        objectName: "sidecarConflict"
        property bool confirming: false
        readonly property bool shown: info.metadata.sidecar === "conflict"
        Layout.fillWidth: true
        Layout.preferredHeight: conflictColumn.implicitHeight + 16
        visible: shown
        onShownChanged: confirming = false
        radius: theme.radii.control
        color: theme.surface.clear
        border.color: theme.accent
        Accessible.role: Accessible.AlertMessage
        Accessible.name: conflictText.text

        ColumnLayout {
            id: conflictColumn
            anchors.fill: parent
            anchors.margins: 8
            spacing: 4
            Label {
                id: conflictText
                objectName: "sidecarConflictText"
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                horizontalAlignment: Text.AlignLeft
                textFormat: Text.PlainText
                text: conflictBanner.confirming
                      ? qsTr("Replace the title, caption, creator, copyright, IPTC fields, keywords, and any capture time override in %1 with Photo Lab's? If Creator or Copyright is blank in Photo Lab, overwriting clears that field in the sidecar. Removed keywords also leave Lightroom's keyword hierarchy. All other sidecar fields are kept.")
                            .arg(info.metadata.sidecarName ?? "")
                      : qsTr("%1 has changed since Photo Lab last read or wrote it. Nothing was written.")
                            .arg(info.metadata.sidecarName ?? "")
            }
            Flow {
                Layout.fillWidth: true
                spacing: 6
                ActionButton {
                    objectName: "loadSidecar"
                    visible: !conflictBanner.confirming
                    enabled: info.canEdit && !backend.sidecarWriting
                    text: qsTr("Load from sidecar")
                    Accessible.name: text
                    onClicked: info.loadSidecar()
                }
                ActionButton {
                    objectName: "overwriteSidecar"
                    visible: !conflictBanner.confirming
                    enabled: info.canEdit && !backend.sidecarWriting
                    text: qsTr("Overwrite sidecar")
                    Accessible.name: text
                    onClicked: {
                        conflictBanner.confirming = true
                        confirmOverwrite.forceActiveFocus()
                    }
                }
                ActionButton {
                    id: confirmOverwrite
                    objectName: "confirmOverwriteSidecar"
                    visible: conflictBanner.confirming
                    enabled: info.canEdit && !backend.sidecarWriting
                    highlighted: true
                    text: qsTr("Overwrite")
                    Accessible.name: qsTr("Confirm overwriting the sidecar")
                    onClicked: {
                        conflictBanner.confirming = false
                        info.writeSidecar(true)
                    }
                }
                ActionButton {
                    objectName: "cancelOverwriteSidecar"
                    visible: conflictBanner.confirming
                    text: qsTr("Cancel")
                    Accessible.name: qsTr("Cancel overwriting the sidecar")
                    onClicked: conflictBanner.confirming = false
                }
            }
        }
    }
    MetadataField { id: titleField; key: "title"; label: qsTr("Title") }
    FieldError { field: titleField }
    AppTextArea {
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
    // The catalog's keyword tree and keyword sets (issue #236).
    SectionTitle { text: qsTr("Keyword tree") }
    KeywordTreeEditor {
        id: keywordTreeEditor
        objectName: "keywordTreeEditor"
        Layout.fillWidth: true
        photo: info.photo
        canChange: backend.catalogEnabled && !backend.catalogTransfer && !backend.catalogLoadError
        canApply: info.canEdit
        compact: info.compact
    }

    // IPTC Core (issue #235), written to sidecars and exports as XMP only.
    SectionTitle { text: qsTr("IPTC") }
    MetadataField { id: headlineField; key: "headline"; label: qsTr("Headline") }
    FieldError { field: headlineField }
    MetadataField { id: jobIdField; key: "jobId"; label: qsTr("Job identifier") }
    FieldError { field: jobIdField }
    MetadataArea { id: instructionsField; key: "instructions"; label: qsTr("Instructions") }
    FieldError { field: instructionsField }
    MetadataField { id: creditField; key: "credit"; label: qsTr("Credit line") }
    FieldError { field: creditField }
    MetadataField { id: sourceField; key: "source"; label: qsTr("Source") }
    FieldError { field: sourceField }
    MetadataArea { id: usageTermsField; key: "usageTerms"; label: qsTr("Usage terms") }
    FieldError { field: usageTermsField }

    // Place names are location: an export includes them only with "Include location" (decision 3).
    SectionTitle { text: qsTr("Location names") }
    MetadataField { id: sublocationField; key: "sublocation"; label: qsTr("Sublocation") }
    FieldError { field: sublocationField }
    MetadataField { id: cityField; key: "city"; label: qsTr("City") }
    FieldError { field: cityField }
    MetadataField { id: stateField; key: "state"; label: qsTr("State or province") }
    FieldError { field: stateField }
    MetadataField { id: countryField; key: "country"; label: qsTr("Country") }
    FieldError { field: countryField }

    SectionTitle { text: qsTr("Creator contact") }
    MetadataArea { id: contactAddressField; key: "contactAddress"; label: qsTr("Address") }
    FieldError { field: contactAddressField }
    MetadataField { id: contactCityField; key: "contactCity"; label: qsTr("City"); Accessible.name: qsTr("Contact city") }
    FieldError { field: contactCityField }
    MetadataField {
        id: contactRegionField; key: "contactRegion"; label: qsTr("State or province")
        Accessible.name: qsTr("Contact state or province")
    }
    FieldError { field: contactRegionField }
    MetadataField { id: contactPostalCodeField; key: "contactPostalCode"; label: qsTr("Postal code") }
    FieldError { field: contactPostalCodeField }
    MetadataField {
        id: contactCountryField; key: "contactCountry"; label: qsTr("Country"); Accessible.name: qsTr("Contact country")
    }
    FieldError { field: contactCountryField }
    MetadataField { id: contactPhoneField; key: "contactPhone"; label: qsTr("Phone") }
    FieldError { field: contactPhoneField }
    MetadataField { id: contactEmailField; key: "contactEmail"; label: qsTr("Email") }
    FieldError { field: contactEmailField }
    MetadataField { id: contactWebsiteField; key: "contactWebsite"; label: qsTr("Website") }
    FieldError { field: contactWebsiteField }

    // Saves chosen fields as a preset, or applies one (issue #235).
    ActionButton {
        objectName: "metadataPresets"
        Layout.topMargin: info.compact ? 4 : 8
        enabled: backend.selected >= 0
        text: qsTr("Metadata presets…")
        Accessible.name: qsTr("Metadata presets")
        onClicked: info.showMetadataPresets()
    }

    AppDialog {
        id: clearDialog
        objectName: "clearLanguagesDialog"
        property list<string> languages
        property string sha256
        title: qsTr("Clear all languages?")
        standardButtons: Dialog.Cancel | Dialog.Ok
        onAccepted: {
            const result = backend.confirmLanguageClear(info.photo, languages, sha256)
            info.sidecarMessage = result === "started" ? "" : info.sidecarText(result)
        }
        Label {
            width: 380
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            text: qsTr("Clearing these fields will also remove translations from the sidecar:\n%1").arg(clearDialog.languages.join("\n"))
        }
    }

    // Writes the catalog's fields beside the original, only when asked.
    ActionButton {
        objectName: "writeSidecar"
        Layout.topMargin: info.compact ? 4 : 8
        enabled: info.canEdit && info.metadata.sidecar !== "conflict" && !backend.sidecarWriting && !backend.isVirtualCopy
        text: qsTr("Write metadata to sidecar")
        Accessible.name: text
        Accessible.description: qsTr("Writes the title, caption, creator, copyright, IPTC fields, capture time, and keywords to an XMP file beside the original")
        onClicked: info.writeSidecar(false)
    }
    // A sidecar belongs to the file, which a virtual copy shares with its original (issue #16).
    Label {
        objectName: "virtualCopySidecarNote"
        Layout.fillWidth: true
        visible: backend.isVirtualCopy
        wrapMode: Text.Wrap
        color: theme.text.secondary
        text: qsTr("A virtual copy shares its original's sidecar. Write it from the original.")
    }
    Label {
        objectName: "sidecarMessage"
        Layout.fillWidth: true
        visible: text !== ""
        wrapMode: Text.Wrap
        color: theme.accent
        horizontalAlignment: Text.AlignLeft
        textFormat: Text.PlainText
        text: info.sidecarMessage
    }
}
