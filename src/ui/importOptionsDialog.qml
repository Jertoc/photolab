import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    id: dialog
    objectName: "ImportOptionsDialog"
    title: qsTr("Import Photos")
    width: 620
    height: 520
    
    property var sourcePath: ""
    property string importMode: "Copy"
    property bool checkDuplicates: false
    property int duplicatePolicy: DuplicateFinder.PolicyAsk // Skip, Keep, Ask
    property string folderPrefix: ""
    property string datePattern: "YYYY-MM-DD"
    property bool useRenameTemplate: false
    property string renameTemplate: "{date}/{base}"
    
    Component.onCompleted: {
        if (importMode !== "Copy") {
            importMode = "Copy"
        }
        if (!checkDuplicates) {
            duplicatePolicy = DuplicateFinder.PolicySkipAll
        }
    }
    
    Connections {
        target: backend
        function onCatalogLoadError() {
            dialog.close()
        }
    }
    
    header: DialogHeader {
        title: qsTr("Import Photos from:")
        subTitle: sourcePath || " (No file selected)"
        buttons: DialogButtonBox {
            standardButtons: Dialog.Close | Dialog.Cancel
            rejectButton: buttonCancel
            acceptButton: buttonImport
            
            Button {
                id: buttonImport
                text: qsTr("Import Selected")
                enabled: true
                onClicked: importPhotos()
            }
            
            Button {
                id: buttonCancel
                text: qsTr("Cancel")
                onClicked: dialog.close()
            }
        }
    }
    
    contentItem: ColumnLayout {
        spacing: 12
        padding: 0
        
        // Source Folder Display (Read-only)
        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            
            Label {
                text: qsTr("Source:")
                font.bold: true
            }
            
            Text {
                id: sourcePathLabel
                text: sourcePath || " (No file selected)"
                color: theme.foreground
                elide: Text.ElideRight
            }
        }
        
        // Import Mode Selection
        RowLayout {
            Layout.fillWidth: true
            spacing: 12
            
            Button {
                text: qsTr("Copy Photos")
                width: availableWidth / 2 - 6
                Material.roundedScale: theme.radius
                padding: 5
                onClicked: { importMode = "Copy" }
                
                background: Rectangle {
                    radius: theme.radius
                    border.color: (importMode === "Copy") ? theme.accent : win.line
                    color: (importMode === "Copy") ? Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.1)) : "transparent"
                }
                
                contentItem: Label {
                    text: parent.text
                    color: (importMode === "Copy") ? theme.accentForeground : theme.foreground
                }
            }
            
            Button {
                text: qsTr("Add as Reference")
                width: availableWidth / 2 - 6
                Material.roundedScale: theme.radius
                padding: 5
                onClicked: { importMode = "Reference" }
                
                background: Rectangle {
                    radius: theme.radius
                    border.color: (importMode === "Reference") ? theme.accent : win.line
                    color: (importMode === "Reference") ? Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.1)) : "transparent"
                }
                
                contentItem: Label {
                    text: parent.text
                    color: (importMode === "Reference") ? theme.accentForeground : theme.foreground
                }
            }
        }
        
        // Duplicate Detection Toggle + Policy
        ColumnLayout {
            spacing: 6
            
            RowLayout {
                Layout.fillWidth: true
                
                CheckBox {
                    id: checkDuplicatesControl
                    text: qsTr("Check for duplicates before import")
                    layoutDirection: Layout.RightToLeft
                    checked: checkDuplicates
                    
                    onCheckedChanged: {
                        checkDuplicates = checked
                        if (checkDuplicates) {
                            duplicateFinder.visible = true
                        } else {
                            duplicatePolicy = DuplicateFinder.PolicySkipAll
                        }
                    }
                }
            }
            
            // Only show policy selection when duplicates checking is enabled
            ColumnLayout {
                id: duplicateFinder
                Layout.fillWidth: true
                visible: checkDuplicates && !dialog.accepted
                
                Label {
                    text: qsTr("Action on duplicate detected:")
                    font.bold: true
                }
                
                RowLayout {
                    spacing: 6
                    
                    RadioButton {
                        id: radioSkip
                        text: qsTr("Skip import (keep existing)")
                        checked: duplicatePolicy === DuplicateFinder.PolicySkipAll
                        
                        onClicked: {
                            duplicatePolicy = DuplicateFinder.PolicySkipAll
                        }
                    }
                    
                    RadioButton {
                        id: radioKeepBoth
                        text: qsTr("Keep both files")
                        checked: duplicatePolicy === DuplicateFinder.PolicyKeepBoth
                        
                        onClicked: {
                            duplicatePolicy = DuplicateFinder.PolicyKeepBoth
                        }
                    }
                    
                    // Note: "Ask" policy is not implemented in UI yet, skip for now
                }
            }
        }
        
        Divider {}
        
        // Folder Organization Settings
        ColumnLayout {
            spacing: 8
            
            Label {
                text: qsTr("Folder Organization:")
                font.bold: true
            }
            
            TextField {
                id: folderPrefixField
                placeholderText: qsTr("Optional: Add a prefix like 'My Photos'")
                Layout.fillWidth: true
                
                onTextChanged: {
                    folderPrefix = text
                }
            }
            
            RowLayout {
                spacing: 8
                
                Label {
                    text: qsTr("Date Format:")
                    font.size: 12
                }
                
                TextField {
                    id: datePatternField
                    placeholderText: "YYYY-MM-DD"
                    Layout.fillWidth: true
                    
                    onTextChanged: {
                        datePattern = text
                    }
                    
                    validator: QValidator {}
                }
            }
            
            // Advanced rename template (optional, can be hidden initially)
            ColumnLayout {
                spacing: 6
                
                Label {
                    text: qsTr("Filename Template (advanced):")
                    font.size: 12
                }
                
                TextField {
                    id: renameTemplateField
                    placeholderText: "{date}/{base}.ext"
                    Layout.fillWidth: true
                    
                    onTextChanged: {
                        renameTemplate = text
                    }
                }
                
                Label {
                    text: qsTr("Supported placeholders:")
                    font.size: 10
                }
                
                Text {
                    text: "date={date}, base={base}, ext={ext}"
                    wrapMode: Text.WordWrap
                    Layout.fillWidth: true
                }
            }
        }
        
        Divider {}
        
        // Progress and Status Area (optional for UI feedback)
        Label {
            text: qsTr("Import will process files in parallel batches.")
            color: Qt.rgba(0, 0.5, 0, 1)
        }
    }
}

// Duplicate Policy enum constants - define these in a header file or global scope
enum DuplicateFinder {
    PolicySkipAll = 0,  // Skip all duplicates (default when disabled)
    PolicyAsk = 1,      // Show confirmation for each duplicate
    PolicyKeepBoth = 2  // Keep both files even if similar
}
