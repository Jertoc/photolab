#pragma once

#include "exportname.h"
#include "metadatapresets.h"

#include <QSet>
#include <QString>
#include <QStringList>
#include <functional>
#include <optional>

// How a copy import names its copies (issue #240): by a file name template, with export's tokens and
// rules, and in date folders. Both off is the copy import of issue #6, with its optional prefix.
struct CopyNaming {
    // An export file name template ({name}, {date}, {time}, {title}, {counter}); empty keeps the
    // original's file name.
    QString nameTemplate;
    // Each copy goes in "<year>/<year-month-day>" of its capture time, or "undated".
    bool dateFolders = false;
    // Put before the original's file name when there is no template, as issue #6's prefix.
    QString prefix;
    bool isSet() const { return !nameTemplate.isEmpty() || dateFolders; }
    bool isValid() const {
        return (nameTemplate.isEmpty() || isValidNameTemplate(nameTemplate)) && !prefix.contains('/') &&
               !prefix.contains(QChar(92)) && !prefix.contains(QChar::Null);
    }
};

// The folder name for a capture time as the camera's clock stated it ("2026-12-16T14:30:45", any
// fraction or offset ignored, never moved to another zone): "2026/2026-12-16", or "undated" without one.
QString importDateFolder(const QString &capturedAt);

// What a copy's name is made from: the original's base name, its own capture time (the camera's wall
// clock), and the title the new photo will have (its sidecar's, then a metadata preset's).
struct CopySource {
    QString path;
    ExportNameFields fields;
};

// Reads what naming needs from the original at path, the same way the import worker reads it: the
// file's capture time, and the title its sidecar and the metadata preset give.
CopySource readCopySource(const QString &path, const std::optional<MetadataPreset> &metadataPreset);

// The path in destination the copy of source takes: in its date folder when asked, named by the
// template, or else by the prefix and its own file name, numbered " (2)", " (3)", and so on. Never a path a file or
// symlink holds, nor one whose importPathKey is in reserved (cataloged originals, even missing ones,
// and the batch's earlier copies). Empty when nothing is free. Doesn't reserve it.
QString plannedCopyPath(const QString &destination, const CopyNaming &naming, const CopySource &source,
                        const QSet<QString> &reserved);

// The paths a copy import of sources into destination writes, in order: each is planned with the ones
// before it reserved, so a preview of the first photos gives exactly the names the import gives them.
// reserved gains every planned path. An empty entry is a copy with no free name.
QStringList planCopyPaths(const QList<CopySource> &sources, const QString &destination, const CopyNaming &naming,
                          QSet<QString> &reserved);
