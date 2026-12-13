#include "editpresets.h"

#include "catalog.h"
#include "exportpresets.h"
#include "imaging/develop.h"
#include "imaging/editfields.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <cmath>

namespace {
constexpr int fileVersion = 1;
constexpr auto fileType = "photolab-edit-preset";
// Far more than anyone keeps; a larger file isn't a presets file.
constexpr qint64 maximumFileBytes = 1024 * 1024;
constexpr int maximumSide = 1'000'000;

QString nameKey(const QString &name) {
    return name.trimmed().toCaseFolded();
}

// The groups in editfields order, or nullopt when one is unknown, repeated, or not for presets (a
// camera profile), or there are none.
std::optional<QStringList> orderedGroups(const QStringList &groups) {
    QStringList ordered;
    for (const auto &group : editfields::groups())
        if (group.inPresets && groups.contains(QLatin1String(group.key)))
            ordered << QLatin1String(group.key);
    if (ordered.isEmpty() || ordered.size() != groups.size())
        return std::nullopt;
    return ordered;
}

// The stored recipe: the catalog's encoding with only the groups' fields.
QJsonObject recipeObject(const EditPreset &preset) {
    const auto full = QJsonDocument::fromJson(catalogRecipe(preset.edits).toUtf8()).object();
    const auto fields = editfields::fieldsOf(preset.groups);
    QJsonObject recipe;
    for (auto it = full.begin(); it != full.end(); ++it)
        if (fields.contains(it.key()))
            recipe.insert(it.key(), it.value());
    return recipe;
}

QJsonObject presetObject(const EditPreset &preset) {
    return QJsonObject{{"name", preset.name},
                       {"groups", QJsonArray::fromStringList(preset.groups)},
                       {"size", QJsonObject{{"width", preset.size.width()}, {"height", preset.size.height()}}},
                       {"recipe", recipeObject(preset)}};
}

std::optional<int> side(const QJsonValue &value) {
    if (!value.isDouble())
        return std::nullopt;
    const double number = value.toDouble();
    if (number != std::floor(number) || number < 1 || number > maximumSide)
        return std::nullopt;
    return int(number);
}

// A preset from its JSON, or nullopt when anything is missing, of the wrong type, out of range, or a
// recipe key outside its groups.
std::optional<EditPreset> readPreset(const QJsonValue &value) {
    if (!value.isObject())
        return std::nullopt;
    const auto object = value.toObject();
    const auto name = object.value("name"), groupsValue = object.value("groups"), recipe = object.value("recipe");
    const auto size = object.value("size").toObject();
    if (!name.isString() || !isValidPresetName(name.toString()) || !groupsValue.isArray() || !recipe.isObject())
        return std::nullopt;
    QStringList groups;
    for (const auto &group : groupsValue.toArray()) {
        if (!group.isString())
            return std::nullopt;
        groups << group.toString();
    }
    const auto ordered = orderedGroups(groups);
    const auto width = side(size.value("width")), height = side(size.value("height"));
    if (!ordered || !width || !height)
        return std::nullopt;
    const auto fields = editfields::fieldsOf(*ordered);
    for (const auto &key : recipe.toObject().keys())
        if (!fields.contains(key))
            return std::nullopt;
    EditPreset preset{name.toString().trimmed(), *ordered, QSize(*width, *height), {}};
    if (!readCatalogRecipe(QString::fromUtf8(QJsonDocument(recipe.toObject()).toJson(QJsonDocument::Compact)),
                           preset.size, preset.edits))
        return std::nullopt;
    return preset;
}

bool validPreset(const EditPreset &preset) {
    return isValidPresetName(preset.name) && orderedGroups(preset.groups) == preset.groups &&
           preset.size.width() >= 1 && preset.size.height() >= 1 && preset.size.width() <= maximumSide &&
           preset.size.height() <= maximumSide;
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

QString writeAtomically(const QString &path, const QJsonObject &root) {
    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
        return QStringLiteral("The folder could not be created.");
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(root).toJson()) < 0 || !file.commit())
        return QStringLiteral("The file could not be written.");
    return {};
}
}  // namespace

QString editPresetsPath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/photolab/edit-presets.json";
}

EditPresets loadEditPresets(const QString &path) {
    EditPresets result;
    if (!QFile::exists(path))
        return result;
    const QString invalid = QStringLiteral("The edit presets file %1 can't be read.").arg(path);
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

QString saveEditPresets(const QString &path, const QList<EditPreset> &presets) {
    QJsonArray array;
    QSet<QString> names;
    for (const auto &preset : presets) {
        if (!validPreset(preset) || names.contains(nameKey(preset.name)))
            return QStringLiteral("A preset needs a unique name of 1 to 64 characters and at least one group.");
        names.insert(nameKey(preset.name));
        array.append(presetObject(preset));
    }
    return writeAtomically(path, QJsonObject{{"version", fileVersion}, {"presets", array}});
}

const EditPreset *findEditPreset(const QList<EditPreset> &presets, const QString &name) {
    const QString key = nameKey(name);
    for (const auto &preset : presets)
        if (nameKey(preset.name) == key)
            return &preset;
    return nullptr;
}

std::optional<EditPreset> makeEditPreset(const QString &name, const QStringList &groups, QSize size,
                                         const Adjustments &edits) {
    const auto ordered = orderedGroups(groups);
    if (!isValidPresetName(name) || !ordered || size.width() < 1 || size.height() < 1 ||
        size.width() > maximumSide || size.height() > maximumSide)
        return std::nullopt;
    // Only the groups' fields, so what's kept is what the file will hold. A crop without its rotation
    // is in the turned photo's frame, so that frame is the preset's size and the crop stays exact.
    const auto fields = editfields::fieldsOf(*ordered);
    const QSize presetSize = fields.contains("crop") && !fields.contains("rotation") ? rotatedSize(size, edits.rotation) : size;
    EditPreset preset{name.trimmed(), *ordered, presetSize, {}};
    preset.edits = editfields::apply(Adjustments{}, presetSize, edits, size, fields);
    return preset;
}

QString writeEditPresetFile(const QString &path, const EditPreset &preset) {
    if (!validPreset(preset))
        return QStringLiteral("The preset is invalid.");
    return writeAtomically(path, QJsonObject{{"type", fileType}, {"version", fileVersion}, {"preset", presetObject(preset)}});
}

EditPresetFile readEditPresetFile(const QString &path) {
    EditPresetFile result;
    if (QFileInfo(path).size() > maximumFileBytes) {
        result.error = QStringLiteral("tooLarge");
        return result;
    }
    const auto root = readObject(path);
    const int version = root ? root->value("version").toInt(-1) : -1;
    if (!root || root->value("type").toString() != QLatin1String(fileType) || version < 1 || version > fileVersion) {
        result.error = QStringLiteral("notPreset");
        return result;
    }
    result.preset = readPreset(root->value("preset"));
    if (!result.preset)
        result.error = QStringLiteral("invalid");
    return result;
}
