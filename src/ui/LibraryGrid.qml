import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Library Grid View - Issue #5 implementation (v1.0)
// Displays photos grouped by source folder in horizontal scrollable grid
//
// Usage in Main.qml:
//   libraryView: LibraryGrid { visible: win.viewMode === LibraryView }
//
// Properties exposed to parent window:
//   tileWidth - Width of each thumbnail tile (default: 160)
//   theme - Color scheme ("light" or "dark")

LibraryGrid {
    id: libraryGrid
    
    // Tile configuration properties
    property real tileWidth: 160
    property int spacing: 8
    property string theme: backend.theme || "light"
    
    // Internal storage for folders list
    property var _folders: []
    
    // Readonly folder list (populated automatically when model available)
    readonly property var folders: libraryGrid._folders.length > 0 ? 
                                   libraryGrid._folders : 
                                   libraryGrid._collectFolders()
    
    function _collectFolders() {
        if (!backend || !backend.photoModel) {
            return []
        }
        
        var seen = {}
        for (var row = 0; row < backend.photoModel.rowCount(); ++row) {
            var idx = backend.photoModel.index(row, 0)
            var pathData = backend.photoModel.data(idx, Qt.DisplayRole).toString() || ""
            
            if (!pathData) continue
            
            // Extract folder from full path using substring
            var lastSlash = pathData.lastIndexOf("/")
            if (lastSlash >= 0) {
                seen[pathData.substring(0, lastSlash)] = true
            } else {
                seen["Uncategorized"] = true
            }
        }
        
        return Object.keys(seen).sort()
    }
    
    // Populate folders when component is created and model is ready
    Component.onCompleted: {
        if (backend && backend.photoModel) {
            _folders = _collectFolders()
        } else {
            // Schedule refresh for next frame when model becomes available
            setTimeout(function() {
                if (model.length > 0) {
                    _folders = _collectFolders()
                }
            }, 10)
        }
    }
    
    // Function to get photos for a specific folder from backend
    function getPhotosForFolder(folderName) {
        return backend.photosFilteredByFolder(folderName) || []
    }
    
    // Main scroll container with horizontal scrolling
    ScrollView {
        anchors.fill: parent
        clip: true
        
        Rectangle {
            anchors.fill: parent
            color: Qt.tint(libraryGrid.theme, Qt.rgba(0.95, 0.96, 0.97, 1))
            
            Item {
                anchors.fill: parent
                
                // Repeater showing one section per folder
                Repeater {
                    id: folderGroupsRepeater
                    
                    model: libraryGrid.folders || []
                    
                    delegate: FolderGroupItem {
                        property string folderName: currentData
                        
                        Rectangle {
                            anchors.fill: parent
                            color: Qt.tint(libraryGrid.theme, Qt.rgba(0.93, 0.94, 0.95, 1))
                            
                            RowLayout {
                                anchors.fill: parent
                                
                                // Left side - folder label (80px)
                                Rectangle {
                                    Layout.preferredWidth: 80
                                    height: parent.height
                                    
                                    color: Qt.tint(libraryGrid.theme, Qt.rgba(0.87, 0.88, 0.89, 1))
                                    
                                    Label {
                                        anchors.centerIn: parent
                                        text: folderName || "Uncategorized"
                                        font.pixelSize: 12
                                        elide: Text.ElideMiddle
                                    }
                                }
                                
                                // Right side - grid of thumbnail tiles for this folder
                                GridView {
                                    Layout.fillWidth: true
                                    clip: true
                                    
                                    cellWidth: libraryGrid.tileWidth + spacing * 2
                                    cellHeight: Math.max(80, 
                                                 (libraryGrid.tileWidth + spacing * 2) * 0.66)
                                    
                                    model: libraryGrid.getPhotosForFolder(folderName)
                                    
                                    delegate: ThumbnailTile {}
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}

// Folder group item containing label and thumbnail grid
FolderGroupItem {
    property string folder: ""
    
    Rectangle {
        anchors.fill: parent
        
        color: Qt.tint(theme, Qt.rgba(0.93, 0.94, 0.95, 1))
        
        RowLayout {
            anchors.fill: parent
            
            // Folder label on left (80px)
            Rectangle {
                Layout.preferredWidth: 80
                height: parent.height
                
                color: Qt.tint(theme, Qt.rgba(0.87, 0.88, 0.89, 1))
                
                Label {
                    anchors.centerIn: parent
                    text: folder || "Uncategorized"
                    font.pixelSize: 12
                    elide: Text.ElideMiddle
                }
            }
            
            // Thumbnail grid for photos in this folder
            GridView {
                Layout.fillWidth: true
                clip: true
                
                cellWidth: LibraryGrid.tileWidth + spacing * 2
                cellHeight: Math.max(80, (cellWidth) * 0.66)
                
                model: libraryGrid.getPhotosForFolder(folder)
                
                delegate: ThumbnailTile {}
            }
        }
    }
}

// Thumbnail tile for single photo in grid
ThumbnailTile {
    Rectangle {
        width: parent.width
        height: Math.max(80, (parent.width) * 0.66)
        
        color: Qt.tint(libraryGrid.theme, Qt.rgba(0.88, 0.89, 0.90, 1))
        
        onClicked: {
            if (contextModel.row >= 0) {
                backend.select(contextModel.row)
            }
        }
    }
}
