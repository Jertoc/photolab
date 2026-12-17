#pragma once

#include "catalog.h"

#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>
#include <optional>

// Named metadata presets (issue #235), kept per user in one JSON file that every catalog shares, like
// edit and export presets: not part of a catalog or its backups. A preset sets only the fields it
// holds; a field it holds with an empty value clears that field, and a field it doesn't hold is left
// alone. It covers the title, caption, creator, copyright, and the IPTC fields (iptc::fields), never
// the capture-time override or keywords.
struct MetadataPreset {
    // Validated as export preset names are (isValidPresetName).
    QString name;
    // Field key ("title", "city", ...) to the value it sets, as MetadataController::cleanedValue
    // stores it. At least one.
    QMap<QString, QString> fields;
};

struct MetadataPresets {
    QList<MetadataPreset> presets;
    // Why the file couldn't be read; empty when it was read or doesn't exist yet. A file that can't
    // be read is never written over.
    QString error;
};

// The field keys a metadata preset may hold, in the Info tab's order.
QStringList metadataPresetFields();
// $XDG_CONFIG_HOME/photolab/metadata-presets.json, by default under ~/.config.
QString metadataPresetsPath();
MetadataPresets loadMetadataPresets(const QString &path);
// Writes presets atomically, creating the folder. Refuses invalid or duplicate names (ignoring case)
// and invalid presets. Returns an error, or empty on success.
QString saveMetadataPresets(const QString &path, const QList<MetadataPreset> &presets);
// The preset named name, ignoring case, or nullptr.
const MetadataPreset *findMetadataPreset(const QList<MetadataPreset> &presets, const QString &name);
// A preset setting these fields to their cleaned values; nullopt when the name is invalid, there are
// no fields, or a field isn't one a preset may hold.
std::optional<MetadataPreset> makeMetadataPreset(const QString &name, const QMap<QString, QString> &fields);
// Sets the preset's fields of metadata, marking each IPTC field it sets as the catalog's own
// (PhotoMetadata::iptcUnread). Returns whether anything changed.
bool applyMetadataPreset(PhotoMetadata &metadata, const MetadataPreset &preset);
