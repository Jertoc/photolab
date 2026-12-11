#include "exportpresets.h"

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
#include <optional>

namespace {
// Version 2 added nameTemplate, version 3 sharpening, version 4 the watermark, and version 5 the color
// profile; older files read with the default template, sharpening off, no watermark, and sRGB.
constexpr int fileVersion = 5;

// A whole number in [low, high] from a JSON number, else nullopt.
std::optional<int> wholeNumber(const QJsonValue &value, int low, int high) {
    if (!value.isDouble())
        return std::nullopt;
    const double number = value.toDouble();
    if (number != std::floor(number) || number < low || number > high)
        return std::nullopt;
    return int(number);
}
// Far more than anyone keeps; a larger file isn't a presets file.
constexpr qint64 maximumFileBytes = 1024 * 1024;

QString nameKey(const QString &name) {
    return name.trimmed().toCaseFolded();
}

// The options a preset stores, or nullopt when a field is missing, of the wrong type, or out of range.
std::optional<ExportOptions> readOptions(const QJsonObject &object, int version) {
    const auto flag = object.value("includeMetadata"), location = object.value("includeLocation");
    const auto quality = object.value("quality"), longEdge = object.value("longEdge");
    if (!flag.isBool() || !location.isBool() || !quality.isDouble() || !longEdge.isDouble())
        return std::nullopt;
    const double q = quality.toDouble(), e = longEdge.toDouble();
    if (q != std::floor(q) || e != std::floor(e))
        return std::nullopt;
    ExportOptions options;
    // The location implies the metadata, as everywhere else.
    options.includeLocation = location.toBool();
    options.includeMetadata = flag.toBool() || options.includeLocation;
    options.quality = q >= 0 && q <= 1000 ? int(q) : -1;
    options.longEdge = e >= 0 && e <= 1e6 ? int(e) : -1;
    if (version >= 2) {
        const auto nameTemplate = object.value("nameTemplate");
        if (!nameTemplate.isString())
            return std::nullopt;
        options.nameTemplate = nameTemplate.toString();
    }
    if (version >= 3) {
        const auto sharpening = object.value("sharpening");
        if (!sharpening.isDouble() || sharpening.toDouble() != std::floor(sharpening.toDouble()))
            return std::nullopt;
        const double level = sharpening.toDouble();
        options.sharpening = level >= 0 && level <= 100 ? int(level) : -1;
    }
    if (version >= 4) {
        const auto text = object.value("watermarkText");
        const auto position = wholeNumber(object.value("watermarkPosition"), Watermark::BottomRight, Watermark::Center);
        const auto size = wholeNumber(object.value("watermarkSize"), Watermark::minimumSize, Watermark::maximumSize);
        const auto opacity =
            wholeNumber(object.value("watermarkOpacity"), Watermark::minimumOpacity, Watermark::maximumOpacity);
        if (!text.isString() || !position || !size || !opacity)
            return std::nullopt;
        options.watermark = {text.toString().trimmed(), *position, *size, *opacity};
    }
    if (version >= 5) {
        const auto profile = wholeNumber(object.value("colorProfile"), 0, maximumExportProfile);
        if (!profile)
            return std::nullopt;
        options.colorProfile = *profile;
    }
    if (!options.isValid())
        return std::nullopt;
    return options;
}

QString invalid(const QString &path) {
    return QStringLiteral("The export presets file %1 is not one Photo Lab can read.").arg(path);
}
} // namespace

QString exportPresetsPath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/photolab/export-presets.json";
}

bool isValidPresetName(const QString &name) {
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > ExportPreset::maximumNameLength)
        return false;
    // By code point, so an emoji's surrogate pair is fine and a lone surrogate isn't. Controls, line
    // and paragraph separators, and bidirectional overrides would break or disguise the name in a menu.
    for (qsizetype i = 0; i < trimmed.size(); ++i) {
        char32_t c = trimmed[i].unicode();
        if (QChar::isHighSurrogate(c) && i + 1 < trimmed.size() && trimmed[i + 1].isLowSurrogate()) {
            c = QChar::surrogateToUcs4(trimmed[i], trimmed[i + 1]);
            ++i;
        }
        const auto category = QChar::category(c);
        if (category == QChar::Other_Control || category == QChar::Other_Surrogate ||
            category == QChar::Separator_Line || category == QChar::Separator_Paragraph ||
            (c >= 0x202a && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069) || c == 0x200e || c == 0x200f ||
            c == 0xfffe || c == 0xffff)
            return false;
    }
    return true;
}

const ExportPreset *findExportPreset(const QList<ExportPreset> &presets, const QString &name) {
    const QString key = nameKey(name);
    for (const auto &preset : presets) {
        if (nameKey(preset.name) == key)
            return &preset;
    }
    return nullptr;
}

ExportPresets loadExportPresets(const QString &path) {
    ExportPresets result;
    QFile file(path);
    if (!file.exists())
        return result;
    if (!file.open(QIODevice::ReadOnly) || file.size() > maximumFileBytes) {
        result.error = invalid(path);
        return result;
    }
    QJsonParseError parse;
    const auto document = QJsonDocument::fromJson(file.read(maximumFileBytes + 1), &parse);
    const auto root = document.object();
    const int version = root.value("version").toInt(-1);
    if (parse.error != QJsonParseError::NoError || !document.isObject() || version < 1 || version > fileVersion ||
        !root.value("presets").isArray()) {
        result.error = invalid(path);
        return result;
    }
    QSet<QString> names;
    for (const auto &value : root.value("presets").toArray()) {
        const auto object = value.toObject();
        const QString name = object.value("name").toString();
        const auto options = readOptions(object, version);
        if (!value.isObject() || !isValidPresetName(name) || !options || names.contains(nameKey(name))) {
            result.presets.clear();
            result.error = invalid(path);
            return result;
        }
        names.insert(nameKey(name));
        result.presets.append({name.trimmed(), *options});
    }
    return result;
}

QString saveExportPresets(const QString &path, const QList<ExportPreset> &presets) {
    QJsonArray array;
    QSet<QString> names;
    for (const auto &preset : presets) {
        if (!isValidPresetName(preset.name) || !preset.options.isValid() || names.contains(nameKey(preset.name)))
            return QStringLiteral("A preset needs a unique name of 1 to 64 characters and valid choices.");
        names.insert(nameKey(preset.name));
        array.append(QJsonObject{{"name", preset.name.trimmed()},
                                 {"includeMetadata", preset.options.includeMetadata || preset.options.includeLocation},
                                 {"includeLocation", preset.options.includeLocation},
                                 {"quality", preset.options.quality},
                                 {"longEdge", preset.options.longEdge},
                                 {"nameTemplate", preset.options.nameTemplate},
                                 {"sharpening", preset.options.sharpening},
                                 {"watermarkText", preset.options.watermark.text},
                                 {"watermarkPosition", preset.options.watermark.position},
                                 {"watermarkSize", preset.options.watermark.size},
                                 {"watermarkOpacity", preset.options.watermark.opacity},
                                 {"colorProfile", preset.options.colorProfile}});
    }
    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
        return QStringLiteral("The folder for export presets could not be created.");
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) ||
        file.write(QJsonDocument(QJsonObject{{"version", fileVersion}, {"presets", array}}).toJson()) < 0 ||
        !file.commit())
        return QStringLiteral("The export presets could not be saved.");
    return {};
}
