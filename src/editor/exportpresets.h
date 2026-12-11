#pragma once

#include "exportfile.h"

#include <QList>
#include <QString>

// Named export choices, kept per user in one JSON file that every catalog and the command line share
// (maintainer decision, issue #10). They aren't part of a catalog or its backups.
struct ExportPreset {
    static constexpr int maximumNameLength = 64;
    QString name;
    ExportOptions options;
};

struct ExportPresets {
    QList<ExportPreset> presets;
    // Why the file couldn't be read; empty when it was read or doesn't exist yet. A file that can't be
    // read is never written over, so the user's presets aren't lost to a newer or damaged file.
    QString error;
};

// $XDG_CONFIG_HOME/photolab/export-presets.json, by default under ~/.config.
QString exportPresetsPath();
// A name is 1 to 64 UTF-16 characters after trimming, with no control characters, lone surrogates,
// line or paragraph separators, or bidirectional controls.
bool isValidPresetName(const QString &name);
// The presets in the file at path, in the file's order. A missing file has none and no error.
ExportPresets loadExportPresets(const QString &path);
// The preset named name, ignoring case, or nullptr.
const ExportPreset *findExportPreset(const QList<ExportPreset> &presets, const QString &name);
// Writes presets to path atomically, creating its folder. Refuses invalid or duplicate names and
// invalid options. Returns an error, or empty on success.
QString saveExportPresets(const QString &path, const QList<ExportPreset> &presets);
