#include "uisettings.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>
#include <optional>

namespace {
constexpr int fileVersion = 1;
// Far more than a few settings; a larger file isn't a settings file.
constexpr qint64 maximumFileBytes = 1024 * 1024;
const QString versionKey = QStringLiteral("version");
const QString followKey = QStringLiteral("followOmarchyTheme");

// The file's JSON: the empty settings when there is no file, or nullopt when there is one this version
// can't use.
std::optional<QJsonObject> readFile(const QString &path) {
    const QFileInfo info(path);
    if (!info.exists() && !info.isSymLink())
        return QJsonObject{{versionKey, fileVersion}};
    QFile file(path);
    if (!info.isFile() || file.size() > maximumFileBytes || !file.open(QIODevice::ReadOnly))
        return std::nullopt;
    QJsonParseError parse;
    const auto document = QJsonDocument::fromJson(file.readAll(), &parse);
    if (parse.error != QJsonParseError::NoError || !document.isObject())
        return std::nullopt;
    const auto root = document.object();
    const auto follow = root.value(followKey);
    if (root.value(versionKey).toInt(-1) != fileVersion || !(follow.isUndefined() || follow.isBool()))
        return std::nullopt;
    return root;
}
} // namespace

UiSettings::UiSettings(const QString &path) : m_path(path) {
    if (const auto root = readFile(path))
        m_followOmarchyTheme = root->value(followKey).toBool(false);
}

QString UiSettings::defaultPath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/photolab/ui-settings.json";
}

bool UiSettings::setFollowOmarchyTheme(bool follow) {
    m_followOmarchyTheme = follow;
    // Read again, so that only this setting changes in the file as it is now.
    auto root = readFile(m_path);
    if (!root)
        return false;
    root->insert(followKey, follow);
    if (!QDir().mkpath(QFileInfo(m_path).absolutePath()))
        return false;
    QSaveFile file(m_path);
    return file.open(QIODevice::WriteOnly) && file.write(QJsonDocument(*root).toJson()) >= 0 && file.commit();
}
