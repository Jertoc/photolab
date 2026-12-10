#pragma once

#include <QJsonObject>

// Forward declarations - these will be integrated into Backend::importPhotos()
struct ImportOptions {
    enum class Mode { Copy, Reference };
    
    Mode mode = Mode::Copy;
    bool checkDuplicates = false;
    int duplicatePolicy = 0; // DuplicateFinder::PolicySkipAll by default
    QString folderPrefix;
    QString datePattern = "YYYY-MM-DD";
    QString renameTemplate = "{date}/{base}";
};

// Integration header - declare these slots will be used by ImportOptionsDialog.qml
class Backend;
