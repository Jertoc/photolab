#pragma once

#include "imaging/adjustments.h"

#include <QList>
#include <QSize>
#include <QString>
#include <QStringList>
#include <optional>

// Named edit presets (issue #15), kept per user in one JSON file that every catalog shares, like
// export presets: not part of a catalog or its backups. A preset applies the fields of its groups
// (editfields::groups) through editfields::apply, as Paste does.
struct EditPreset {
    // Validated as export preset names are (isValidPresetName).
    QString name;
    // Group keys, at least one, each once, in editfields::groups order.
    QStringList groups;
    // The full size, before rotation, of the photo it was saved from, so a crop maps by fraction.
    QSize size;
    // Only the fields of the groups mean anything; the rest are defaults.
    Adjustments edits;
};

struct EditPresets {
    QList<EditPreset> presets;
    // Why the file couldn't be read; empty when it was read or doesn't exist yet. A file that can't
    // be read is never written over.
    QString error;
};

// $XDG_CONFIG_HOME/photolab/edit-presets.json, by default under ~/.config.
QString editPresetsPath();
EditPresets loadEditPresets(const QString &path);
// Writes presets atomically, creating the folder. Refuses invalid or duplicate names (ignoring case)
// and invalid presets. Returns an error, or empty on success.
QString saveEditPresets(const QString &path, const QList<EditPreset> &presets);
// The preset named name, ignoring case, or nullptr.
const EditPreset *findEditPreset(const QList<EditPreset> &presets, const QString &name);
// A preset from these edits of a photo of size, keeping only the groups' fields. Groups are put in
// order; nullopt when the name or groups are invalid.
std::optional<EditPreset> makeEditPreset(const QString &name, const QStringList &groups, QSize size,
                                         const Adjustments &edits);

// One preset as its own file, for sharing: {"type": "photolab-edit-preset", "version": 1, "preset": ...}.
QString writeEditPresetFile(const QString &path, const EditPreset &preset);
struct EditPresetFile {
    std::optional<EditPreset> preset;
    // Empty when read; "tooLarge" over 1 MiB, "notPreset" for another kind of file or a newer version,
    // "invalid" for a damaged preset.
    QString error;
};
EditPresetFile readEditPresetFile(const QString &path);
