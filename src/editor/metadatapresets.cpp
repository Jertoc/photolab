#include "metadatapresets.h"

#include "exportpresets.h"
#include "metadatacontroller.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>

namespace {
constexpr int fileVersion = 1;
// Far more than anyone keeps; a larger file isn't a presets file.
constexpr qint64 maximumFileBytes = 1024 * 1024;

QString nameKey(const QString &name) {
    return name.trimmed().toCaseFolded();
}

// Whether every field is one a preset holds, at least one, each holding its cleaned value.
bool validFields(const QMap<QString, QString> &fields) {
    if (fields.isEmpty())
        return false;
    const QStringList allowed = metadataPresetFields();
    for (auto it = fields.cbegin(); it != fields.cend(); ++it) {
        if (!allowed.contains(it.key()) || MetadataController::cleanedValue(it.key(), it.value()) != it.value())
            return false;
    }
    return true;
}

bool validPreset(const MetadataPreset &preset) {
    return isValidPresetName(preset.name) && validFields(preset.fields);
}

QJsonObject presetObject(const MetadataPreset &preset) {
    QJsonObject fields;
    for (auto it = preset.fields.cbegin(); it != preset.fields.cend(); ++it)
        fields.insert(it.key(), it.value());
    return QJsonObject{{"name", preset.name}, {"fields", fields}};
}

// A preset from its JSON, or nullopt when anything is missing, of the wrong type, or not as a save
// would have written it.
std::optional<MetadataPreset> readPreset(const QJsonValue &value) {
    if (!value.isObject())
        return std::nullopt;
    const auto object = value.toObject();
    const auto name = object.value("name"), fieldsValue = object.value("fields");
    if (!name.isString() || !isValidPresetName(name.toString()) || !fieldsValue.isObject())
        return std::nullopt;
    MetadataPreset preset{name.toString().trimmed(), {}};
    const auto fields = fieldsValue.toObject();
    for (auto it = fields.begin(); it != fields.end(); ++it) {
        if (!it.value().isString())
            return std::nullopt;
        preset.fields.insert(it.key(), it.value().toString());
    }
    if (!validFields(preset.fields))
        return std::nullopt;
    return preset;
}

std::optional<QJsonObject> readObject(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > maximumFileBytes)
        return std::nullopt;
    QJsonParseError parse;
    const auto document = QJsonDocument::fromJson(file.read(maximumFileBytes + 1), &parse);
    if (parse.error != QJsonParseError::NoError || !document.isObject())
        return std::nullopt;
    return document.object();
}
}  // namespace

QStringList metadataPresetFields() {
    QStringList fields{"title", "caption", "creator", "copyright"};
    for (const auto &field : iptc::fields)
        fields << QLatin1String(field.key);
    return fields;
}

QString metadataPresetsPath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) +
           "/photolab/metadata-presets.json";
}

MetadataPresets loadMetadataPresets(const QString &path) {
    MetadataPresets result;
    if (!QFile::exists(path))
        return result;
    const QString invalid = QStringLiteral("The metadata presets file %1 can't be read.").arg(path);
    const auto root = readObject(path);
    const int version = root ? root->value("version").toInt(-1) : -1;
    if (!root || version < 1 || version > fileVersion || !root->value("presets").isArray()) {
        result.error = invalid;
        return result;
    }
    QSet<QString> names;
    for (const auto &value : root->value("presets").toArray()) {
        const auto preset = readPreset(value);
        if (!preset || names.contains(nameKey(preset->name))) {
            result.presets.clear();
            result.error = invalid;
            return result;
        }
        names.insert(nameKey(preset->name));
        result.presets.append(*preset);
    }
    return result;
}

QString saveMetadataPresets(const QString &path, const QList<MetadataPreset> &presets) {
    QJsonArray array;
    QSet<QString> names;
    for (const auto &preset : presets) {
        if (!validPreset(preset) || names.contains(nameKey(preset.name)))
            return QStringLiteral("A preset needs a unique name of 1 to 64 characters and at least one field.");
        names.insert(nameKey(preset.name));
        array.append(presetObject(preset));
    }
    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
        return QStringLiteral("The folder could not be created.");
    QSaveFile file(path);
    const QJsonObject root{{"version", fileVersion}, {"presets", array}};
    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(root).toJson()) < 0 || !file.commit())
        return QStringLiteral("The file could not be written.");
    return {};
}

const MetadataPreset *findMetadataPreset(const QList<MetadataPreset> &presets, const QString &name) {
    const QString key = nameKey(name);
    for (const auto &preset : presets)
        if (nameKey(preset.name) == key)
            return &preset;
    return nullptr;
}

std::optional<MetadataPreset> makeMetadataPreset(const QString &name, const QMap<QString, QString> &fields) {
    if (!isValidPresetName(name) || fields.isEmpty())
        return std::nullopt;
    const QStringList allowed = metadataPresetFields();
    MetadataPreset preset{name.trimmed(), {}};
    for (auto it = fields.cbegin(); it != fields.cend(); ++it) {
        const auto cleaned = MetadataController::cleanedValue(it.key(), it.value());
        if (!allowed.contains(it.key()) || !cleaned)
            return std::nullopt;
        preset.fields.insert(it.key(), *cleaned);
    }
    return preset;
}

bool applyMetadataPreset(PhotoMetadata &metadata, const MetadataPreset &preset) {
    const PhotoMetadata before = metadata;
    for (auto it = preset.fields.cbegin(); it != preset.fields.cend(); ++it) {
        if (const int field = iptc::fieldIndex(it.key()); field >= 0) {
            // The preset decides this field, so a sidecar write writes it, an empty one by removing it.
            metadata.iptc[field] = it.value();
            metadata.iptcUnread &= ~iptc::bit(field);
        } else if (it.key() == "title") {
            metadata.title = it.value();
        } else if (it.key() == "caption") {
            metadata.caption = it.value();
        } else if (it.key() == "creator") {
            metadata.creator = it.value();
        } else if (it.key() == "copyright") {
            metadata.copyright = it.value();
        }
    }
    return !(metadata == before);
}
